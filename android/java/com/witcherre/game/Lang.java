package com.witcherre.game;

import java.util.Locale;

/** English, Russian or Ukrainian UI text by the chosen (else the system) language. */
final class Lang {
    static final int RU = 0, EN = 1, UK = 2;
    private static int lang = -1;

    static void initLang(android.content.Context ctx) {
        lang = ctx.getSharedPreferences("controls", android.content.Context.MODE_PRIVATE).getInt("ui_lang", -1);
    }

    static int current() {
        if (lang >= 0) return lang;
        String l = Locale.getDefault().getLanguage();
        return l.equals("ru") ? RU : l.equals("uk") ? UK : EN;
    }

    static boolean ru() {
        return current() == RU;
    }

    /** shortcut: texts without a Ukrainian version show the Russian one. */
    static String tr(String en, String ru) {
        return current() == EN ? en : ru;
    }

    static String tr(String en, String ru, String uk) {
        int l = current();
        return l == EN ? en : l == UK ? uk : ru;
    }

    /** "English|Русский|Українська" -> the part for the language (a text without bars is language-free). */
    static String pick(String s) {
        String[] p = s.split("\\|");
        return p.length < 3 ? s : p[current() == EN ? 0 : current() == UK ? 2 : 1];
    }
}
