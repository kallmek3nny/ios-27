package org.ios27.host;

import java.nio.charset.StandardCharsets;
import java.util.Base64;
import java.util.function.Predicate;

/** Translate an IME's provisional word and committed text to UIKit edits. */
final class TextEdits {
    private final Predicate<String> send;
    private String composing = "";

    TextEdits(Predicate<String> send) { this.send = send; }

    private static String backspaces(int count) {
        StringBuilder lines = new StringBuilder(count * 2);
        for (int i = 0; i < count; ++i) lines.append("-\n");
        return lines.toString();
    }

    boolean replace(CharSequence value, boolean provisional) {
        if (value == null || value.length() > 16383) return false;
        String next = value.toString();
        if (!composing.equals(next)) {
            int common = 0;
            while (common < composing.length() && common < next.length() &&
                    composing.codePointAt(common) == next.codePointAt(common)) {
                common += Character.charCount(next.codePointAt(common));
            }
            String commands = backspaces(composing.codePointCount(common, composing.length()));
            if (common < next.length()) {
                byte[] utf8 = next.substring(common).getBytes(StandardCharsets.UTF_8);
                commands += "+" + Base64.getEncoder().encodeToString(utf8) + "\n";
            }
            if (!send.test(commands)) return false;
        }
        composing = provisional ? next : "";
        return true;
    }

    boolean delete(int count) {
        if (count < 0 || count > 1024) return false;
        if (count == 0) return true;
        if (!send.test(backspaces(count))) return false;
        int removed = Math.min(count, composing.codePointCount(0, composing.length()));
        composing = composing.substring(0, composing.offsetByCodePoints(composing.length(), -removed));
        return true;
    }

    boolean submit() {
        composing = "";
        return send.test("r\n");
    }

    void finish() { composing = ""; }
}
