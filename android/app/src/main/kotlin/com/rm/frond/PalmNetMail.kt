package com.rm.frond

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.AtomicFile
import androidx.annotation.Keep
import java.io.File
import java.net.InetSocketAddress
import java.net.Socket
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import javax.net.ssl.SSLSocket
import javax.net.ssl.SSLSocketFactory
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject

internal data class PalmNetMailEndpoint(
    val host: String = "",
    val port: Int,
    val startTls: Boolean = false,
    val username: String = "",
    val password: String = "",
) {
    fun json() = JSONObject().put("host", host).put("port", port).put("startTls", startTls)
        .put("username", username).put("password", password)

    companion object {
        fun read(data: JSONObject?, port: Int) = PalmNetMailEndpoint(
            data?.optString("host").orEmpty(),
            data?.optInt("port", port)?.takeIf { it in 1..65535 } ?: port,
            data?.optBoolean("startTls") == true,
            data?.optString("username").orEmpty(),
            data?.optString("password").orEmpty(),
        )
    }
}

internal data class PalmNetMailAccount(
    val sender: String = "",
    val imap: PalmNetMailEndpoint = PalmNetMailEndpoint(port = 993),
    val smtp: PalmNetMailEndpoint = PalmNetMailEndpoint(port = 465),
)

@Keep
internal object PalmNetMail {
    private const val TRANSFORM = "AES/GCM/NoPadding"
    private const val KEY_ALIAS = "frond-palm-net-mail"
    private const val TIMEOUT = 5000

    init {
        System.loadLibrary("frondsync")
    }

    private external fun process(data: ByteArray, fields: Array<ByteArray>, ports: IntArray, socket: MailSocket): ByteArray

    private fun file(context: Context) = AtomicFile(File(context.noBackupFilesDir, "palm-net-mail"))
    private fun keystore() = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }

    fun load(context: Context): PalmNetMailAccount {
        return runCatching {
            val key = keystore().getKey(KEY_ALIAS, null) as? SecretKey ?: return PalmNetMailAccount()
            val encrypted = file(context).readFully()
            require(encrypted.size in 29..65536)
            val cipher = Cipher.getInstance(TRANSFORM)
            cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, encrypted, 0, 12))
            val saved = JSONObject(cipher.doFinal(encrypted, 12, encrypted.size - 12).decodeToString())
            PalmNetMailAccount(
                saved.optString("sender"),
                PalmNetMailEndpoint.read(saved.optJSONObject("imap"), 993),
                PalmNetMailEndpoint.read(saved.optJSONObject("smtp"), 465),
            )
        }.getOrDefault(PalmNetMailAccount())
    }

    fun save(context: Context, account: PalmNetMailAccount): Boolean {
        return runCatching {
            val key = (keystore().getKey(KEY_ALIAS, null) as? SecretKey)
                ?: KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore").run {
                    init(KeyGenParameterSpec.Builder(KEY_ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                        .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                        .setKeySize(256).build())
                    generateKey()
                }
            val cipher = Cipher.getInstance(TRANSFORM)
            cipher.init(Cipher.ENCRYPT_MODE, key)
            require(cipher.iv.size == 12)
            val saved = JSONObject().put("sender", account.sender).put("imap", account.imap.json()).put("smtp", account.smtp.json())
            val encrypted = cipher.iv + cipher.doFinal(saved.toString().encodeToByteArray())
            require(encrypted.size <= 65536)
            val destination = file(context)
            val output = destination.startWrite()
            try {
                output.write(encrypted)
                destination.finishWrite(output)
            } catch (error: java.io.IOException) {
                destination.failWrite(output)
                throw error
            }
        }.isSuccess
    }

    suspend fun fetch(context: Context, argument: String): String = withContext(Dispatchers.IO) {
        val id = argument.substringBefore('\n').toULongOrNull() ?: return@withContext ""
        val hex = argument.substringAfter('\n', "")
        val failure = "$id\nerror"
        if (hex.isEmpty() || hex.length % 2 != 0 || hex.length > 2 * 65536) return@withContext failure
        var output: File? = null
        try {
            val data = ByteArray(hex.length / 2) { at ->
                val high = hex[at * 2].digitToInt(16)
                val low = hex[at * 2 + 1].digitToInt(16)
                ((high shl 4) or low).toByte()
            }
            val account = load(context)
            val fields = arrayOf(
                account.imap.host, account.imap.username, account.imap.password,
                account.smtp.host, account.smtp.username, account.smtp.password, account.sender
            ).map { it.encodeToByteArray() }.toTypedArray()
            val ports = intArrayOf(account.imap.port, if (account.imap.startTls) 1 else 0,
                account.smtp.port, if (account.smtp.startTls) 1 else 0)
            val reply = process(data, fields, ports, MailSocket())
            if (reply.isEmpty()) return@withContext failure
            val file = File.createTempFile("palm-net-mail-", ".reply", context.cacheDir)
            output = file
            file.writeBytes(reply)
            "$id\n${file.absolutePath}"
        } catch (_: Exception) {
            output?.delete()
            failure
        }
    }

    @Keep
    private class MailSocket {
        private var socket: Socket? = null

        fun connect(host: String, port: Int): Boolean = runCatching {
            close()
            val opened = Socket()
            socket = opened
            opened.soTimeout = TIMEOUT
            opened.connect(InetSocketAddress(host, port), TIMEOUT)
        }.isSuccess

        fun startTls(host: String): Boolean = runCatching {
            val connected = socket ?: return false
            val factory = SSLSocketFactory.getDefault() as SSLSocketFactory
            val secure = factory.createSocket(connected, host, connected.port, true) as SSLSocket
            socket = secure
            secure.sslParameters = secure.sslParameters.apply {
                endpointIdentificationAlgorithm = "HTTPS"
                protocols = protocols.filter { it == "TLSv1.2" || it == "TLSv1.3" }.toTypedArray()
            }
            secure.startHandshake()
        }.isSuccess

        fun write(bytes: ByteArray): Boolean = runCatching {
            socket?.getOutputStream()?.write(bytes) ?: return false
        }.isSuccess

        fun read(limit: Int): ByteArray? = runCatching {
            val buffer = ByteArray(limit)
            val count = socket?.getInputStream()?.read(buffer) ?: -1
            if (count <= 0) null else buffer.copyOf(count)
        }.getOrNull()

        fun close() {
            runCatching { socket?.close() }
            socket = null
        }
    }
}
