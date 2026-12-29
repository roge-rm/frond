package com.rm.frond

import java.io.File

internal object MessagingFaxes {
    data class Page(val machineId: String, val machineName: String, val name: String, val modified: Long)

    fun pages(session: Session): List<Page> {
        val folder = File(session.folder, "cards")
        return MessagingNative.faxPages(folder.path).map { name ->
            Page(session.id, session.name, name, File(folder, name).lastModified())
        }
    }

    fun read(session: Session, name: String): ByteArray? =
        MessagingNative.faxPage(File(session.folder, "cards").path, name)
}
