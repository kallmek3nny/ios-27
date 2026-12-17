package org.ios27.host;

import java.nio.charset.StandardCharsets;
import java.util.Base64;

public final class TextEditsTest {
    private static void check(boolean condition) {
        if (!condition) throw new AssertionError();
    }

    public static void main(String[] args) {
        StringBuilder field = new StringBuilder();
        int[] submits = new int[1];
        TextEdits edits = new TextEdits(lines -> {
            for (String line : lines.split("\n")) {
                if (line.equals("-")) field.setLength(field.offsetByCodePoints(field.length(), -1));
                else if (line.equals("r")) submits[0]++;
                else {
                    check(line.startsWith("+"));
                    field.append(new String(Base64.getDecoder().decode(line.substring(1)), StandardCharsets.UTF_8));
                }
            }
            return true;
        });
        check(edits.replace("a", true) && edits.replace("ap", true) && edits.replace("app", true));
        check(edits.replace("app", false) && edits.replace("s", false));
        check(field.toString().equals("apps"));
        check(edits.delete(1) && field.toString().equals("app"));
        check(edits.replace("\ud83d\ude03x", true) && edits.replace("\ud83d\ude09y", true));
        check(edits.delete(1) && edits.replace("\ud83d\ude09z", false));
        check(field.toString().equals("app\ud83d\ude09z"));
        check(edits.replace("\n-\n", true));
        edits.finish();
        check(edits.replace("\u65e5", false) && field.toString().equals("app\ud83d\ude09z\n-\n\u65e5"));
        check(edits.submit() && submits[0] == 1);
        check(!edits.delete(-1) && !edits.delete(1025) && !edits.replace("x".repeat(16384), false));
        TextEdits closed = new TextEdits(lines -> false);
        check(!closed.replace("a", true) && !closed.replace("a", false) && !closed.delete(1) && !closed.submit());
        System.out.println("Text edits passed: composition, delete, Unicode, line framing, limits and disconnect");
    }
}
