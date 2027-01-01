package com.rm.frond

internal object MachineStore {
    init { System.loadLibrary("frondcard") }

    @JvmStatic external fun faxLimit(relative: String): Long
    @JvmStatic external fun geosLimit(device: String, relative: String, unsavedDuplicate: Boolean): Long
    @JvmStatic external fun geosFile(folder: String, device: String, relative: String, unsavedDuplicate: Boolean): Boolean
    @JvmStatic external fun reserve(root: String, id: String): Boolean
    @JvmStatic external fun freeName(base: String, duplicate: Boolean, taken: Array<String>): String
    @JvmStatic external fun ignored(name: String): Boolean
    @JvmStatic external fun packable(name: String): Boolean
    @JvmStatic external fun canExport(locked: Boolean, separateDisk: Boolean, sibo: Boolean, linked: Boolean): Boolean
    @JvmStatic external fun publish(source: String, target: String, names: Array<String>): Boolean
    @JvmStatic external fun removeContents(dir: String, lock: String): Boolean

    // CardChoice and frondMachine::Cards share the order Link, Copy, None.
    @JvmStatic private external fun duplicateCards(choice: Int, hasCard: Boolean, linkAway: Boolean): Int

    fun duplicateChoice(wanted: CardChoice, hasCard: Boolean, linkAway: Boolean) =
        CardChoice.entries.getOrNull(duplicateCards(wanted.ordinal, hasCard, linkAway))

    @JvmStatic private external fun checkImport(magic: Long, version: Long, known: Boolean): Int

    fun importError(magic: Long, version: Long, known: Boolean): String? = when (checkImport(magic, version, known)) {
        0 -> null
        1 -> "That isn't a Frond session."
        2 -> "That machine is from a newer Frond."
        3 -> "That machine is from an older Frond and can't be opened."
        else -> "That machine is for a device Frond can't run here yet."
    }
}
