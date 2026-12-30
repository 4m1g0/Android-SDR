package org.lizardapps.sdr

import android.content.res.Resources

/**
 * Translates what the native code writes in English. The tables are string arrays of `English|translation`, empty for English. In both sides `#` is a
 * number (`#2`, in the translation, the second one) and `*`, one at most, any text, that is translated too. What is not in a table is looked up sentence
 * by sentence, and what is not found stays in English. Another part of the application adds its own array to [TABLES].
 */
object NativeText {
    private val TABLES = intArrayOf(R.array.native_antenna, R.array.native_map)
    @Volatile private var ready: Pair<String, Dictionary>? = null

    fun of(res: Resources, text: String): String {
        val language = res.configuration.locales[0].toLanguageTag()
        val d = ready?.takeIf { it.first == language }?.second ?: Dictionary(TABLES.flatMap { res.getStringArray(it).toList() }).also { ready = language to it }
        return d.translate(text)
    }
}

class Dictionary(rows: List<String>) {
    private val pairs = rows.associate { it.substringBefore('|') to it.substringAfter('|') }
    private val exact = pairs.filterKeys { '*' !in it }
    private val open = pairs.filterKeys { '*' in it }.map { (k, v) -> Triple(k.substringBefore('*'), k.substringAfter('*'), v) }.sortedByDescending { it.first.length + it.second.length }

    fun translate(text: String): String {
        if (pairs.isEmpty() || text.none { it.isLetter() }) return text
        whole(text)?.let { return it }
        val sentences = text.split(BREAK)
        return if (sentences.size == 1) text else sentences.joinToString(" ") { whole(it) ?: it }
    }

    private fun whole(text: String): String? {
        val numbers = NUMBER.findAll(text).map { it.value }.toList()
        val key = NUMBER.replace(text, "#")
        exact[key]?.let { return fill(it, numbers, "") }
        for ((before, after, to) in open) {
            if (key.length < before.length + after.length || !key.startsWith(before) || !key.endsWith(after)) continue
            val skip = before.count { it == '#' }
            val inside = key.substring(before.length, key.length - after.length)
            val taken = inside.count { it == '#' }
            return fill(to, numbers.take(skip) + numbers.drop(skip + taken), translate(fill(inside, numbers.drop(skip).take(taken), "")))
        }
        return null
    }

    private fun fill(template: String, numbers: List<String>, inside: String): String {
        var next = 0
        return SLOT.replace(template) { m -> if (m.value == "*") inside else numbers.getOrElse(if (m.value.length > 1) m.value.drop(1).toInt() - 1 else next++) { "" } }
    }

    private companion object {
        val NUMBER = Regex("""(?<![\w.])[+-]?\d+(?:\.\d+)?(?:e[+-]?\d+)?|\d+(?:\.\d+)?""")
        val SLOT = Regex("""#\d?|\*""")
        val BREAK = Regex("""(?<=[.]) (?=\p{Lu})""")
    }
}
