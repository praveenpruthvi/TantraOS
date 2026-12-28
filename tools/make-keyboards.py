#!/usr/bin/env python3
"""Writes userspace/home/keyboards.h: the on-screen keyboard's Indian layouts.

    tools/make-keyboards.py > userspace/home/keyboards.h

The scripts that come from Brahmi use InScript, the Indian government's
standard: the same sound is on the same key in every script (vowels on the
left, consonants on the right, the second level behind Shift). Unicode gives
these scripts parallel blocks, so one table for Devanagari makes them all;
letters a script does not have are left out, and its own ones are added.
InScript needs 11 to 13 keys a row, which is too narrow on a phone, so its
number row is the first row here and rare letters moved into free places.

Fails if a letter or sign of a script cannot be typed.
"""
import sys
import unicodedata as u

DEV = 0x0900
# rows: normal, shift. "-" is replaced or dropped per script
BASE = [
    ("ृ ँ ः ़ ्र र् ज्ञ त्र क्ष श्र",  "ऋ ॅ ॉ ऍ ऑ ॲ ऽ ॐ ॄ ॠ"),
    ("ौ ै ा ी ू ब ह ग द ज ड",        "औ ऐ आ ई ऊ भ ङ घ ध झ ढ"),
    ("ो े ् ि ु प र क त च ट",        "ओ ए अ इ उ फ ऱ ख थ छ ठ"),
    ("ं म न व ल स य ।",             "ञ ण ऩ ऴ ळ श ष ॥"),
]
DRAVIDIAN = {"ॅ": "ॆ", "ॉ": "ॊ", "ऍ": "ऎ", "ऑ": "ऒ"}   # short e and o instead of the English ones
# id: (name, English name, font, block, extra letters for the first row, swaps)
SCRIPTS = {
    "hi": ("हिन्दी", "Noto Sans Devanagari", 0x0900, ("", ""), {}),
    "bn": ("বাংলা", "Noto Sans Bengali", 0x0980, ("ৰ ৱ য়", "ড় ঢ় ৎ"), {}),
    "pa": ("ਪੰਜਾਬੀ", "Noto Sans Gurmukhi", 0x0A00, ("ੱ ੰ", "ੳ ੲ ੜ ਖ਼ ਗ਼ ਜ਼ ਫ਼ ੴ"), {}),
    "gu": ("ગુજરાતી", "Noto Sans Gujarati", 0x0A80, ("", ""), {}),
    "or": ("ଓଡ଼ିଆ", "Noto Sans Oriya", 0x0B00, ("ୟ", "ଡ଼ ଢ଼ ୱ"), {}),
    "ta": ("தமிழ்", "Noto Sans Tamil", 0x0B80, ("ெ ொ எ ஒ ஃ", "ஸ்ரீ"), DRAVIDIAN),
    "te": ("తెలుగు", "Noto Sans Telugu", 0x0C00, ("ె ొ", ""), DRAVIDIAN),
    "kn": ("ಕನ್ನಡ", "Noto Sans Kannada", 0x0C80, ("ೆ ೊ", "ಁ ಼"), DRAVIDIAN),
    "ml": ("മലയാളം", "Noto Sans Malayalam", 0x0D00, ("െ ൊ ർ ൻ ൽ", "ൾ ൺ ൿ"), DRAVIDIAN),
}
OTHERS = {
    # Urdu, the phonetic layout most Urdu keyboards use
    "ur": ("اردو", "Noto Sans Arabic", [
        ("ق و ع ر ت ے ء ی ہ پ", "ْ ّ ٰ ڑ ٹ َ ئ ِ ۃ ُ"),
        ("ا س د ف گ ھ ج ک ل ۔", "آ ص ڈ ؤ غ ح ض خ أ ؟"),
        ("ز ش چ ط ب ن م ،", "ذ ژ ث ظ ً ں ٔ ؛")]),
    # Santali and Manipuri: in the order of the alphabet
    "sat": ("ᱥᱟᱱᱛᱟᱲᱤ", "Noto Sans Ol Chiki", [
        ("ᱚ ᱛ ᱜ ᱝ ᱞ ᱟ ᱠ ᱡ ᱢ ᱣ", "ᱸ ᱹ ᱺ ᱻ ᱼ ᱽ"),
        ("ᱤ ᱥ ᱦ ᱧ ᱨ ᱩ ᱪ ᱫ ᱬ ᱭ", "᱐ ᱑ ᱒ ᱓ ᱔ ᱕ ᱖ ᱗ ᱘ ᱙"),
        ("ᱮ ᱯ ᱰ ᱱ ᱲ ᱳ ᱴ ᱵ", "ᱶ ᱷ ᱾ ᱿")]),
    "mni": ("ꯃꯤꯇꯩꯂꯣꯟ", "Noto Sans Meetei Mayek", [
        ("ꯀ ꯁ ꯂ ꯃ ꯄ ꯅ ꯆ ꯇ ꯈ", "ꯛ ꯜ ꯝ ꯞ ꯟ ꯠ ꯡ ꯢ"),
        ("ꯉ ꯊ ꯋ ꯌ ꯍ ꯎ ꯏ ꯐ ꯑ", "ꯒ ꯓ ꯔ ꯕ ꯖ ꯗ ꯘ ꯙ ꯚ"),
        ("ꯣ ꯤ ꯥ ꯦ ꯧ ꯨ ꯩ ꯪ", "꯭ ꯫ ꯬")]),
}
# made by the table but not used in the language (or in no font yet)
DROP = {0x0B80: ("।", "॥", "ஶ்ர", "ர்", "்ர", "ஜ்ஞ", "த்ர"), 0x0C80: ("ಁ", "಼"), 0x0C00: ("\u0c3c", "ఴ"),
        0x0D00: ("ശ്ര", "।", "॥", "ഁ", "഼", "ര്")}
ORDER = ["hi", "bn", "te", "ta", "ur", "gu", "kn", "or", "ml", "pa", "sat", "mni"]


def moved(token, block):
    out = ""
    for c in token:
        n = ord(c)
        if c == "ॲ" and block != DEV:       # its place is something else in the other blocks
            return None
        if c in "।॥" or not DEV <= n < DEV + 0x80:
            out += c
            continue
        t = chr(n - DEV + block)
        if u.category(t) == "Cn":
            return None
        out += t
    return out


def label(token):
    """Signs that hang on a letter are shown on a dotted circle, if the script's font has one (not Odia's)."""
    return "◌" + token if u.category(token[0]) in ("Mn", "Mc") and not 0x0B00 <= ord(token[0]) < 0x0B80 else token


def build(name, font, block, extra, swaps):
    rows = []
    for i, pair in enumerate(BASE):
        made = []
        for level, row in enumerate(pair):
            first = extra[0].split()
            keys = [moved(swaps.get(k, k), block) for k in row.split()]
            keys = [k for k in keys if k and k not in DROP.get(block, ())]
            if i == 0:
                keys = extra[level].split() + (keys if not level else [k for k in keys if k not in first])
            made.append(list(dict.fromkeys(u.normalize("NFC", k) if len(k) == 1 else k for k in keys)))
        rows.append(made)
    limit = (11, 11, 11, 8)
    for level in (0, 1):                 # what does not fit moves to a row with room
        for i in range(4):
            while len(rows[i][level]) > limit[i]:
                k = rows[i][level].pop()
                for j, l in ((1, 1), (2, 1), (3, 1), (0, 1), (1, 0), (2, 0), (3, 0), (0, 0)):
                    if len(rows[j][l]) < limit[j]:
                        rows[j][l].append(k)
                        break
                else:
                    sys.exit("%s: no room for %s" % (name, k))
    return rows


# not on the keys: archaic, or for Sanskrit, Vedic and other languages only
RARE = {"hi": "ऀऄऎऒॆॊऺऻॎॏॕॖॗॢॣऌॡ", "bn": "ৼ৾ঀঌৡৢৣৗ়ঽৄৠ৲", "ta": "ௗௐ", "te": "ఀఄఌౡౢౣౕౖౘౙౚౝఴ఼ఽ", "kn": "ಀ಄ಌೡೢೣೕೖೝೞೱೲೳ",
        "ml": "ൟഀഁഄഌൡൢൣൎൗൔൕൖ഻഼ഺഩഽൠൄ", "or": "ଌୡୢୣ୕ୖୗୄୠ", "gu": "ઌૡૢૣૹૺૻૼ૽૾૿", "pa": "ੑੵਁ"}


def check(ident, block, rows):
    have = "".join(k for r in rows for lv in r for k in lv)
    have += u.normalize("NFD", have)
    missing = []
    for n in range(block, block + 0x80):
        c = chr(n)
        if u.category(c) in ("Lo", "Mn", "Mc") and u.normalize("NFD", c) not in have and c not in RARE.get(ident, ""):
            if ident == "hi" and n >= 0x0950:
                continue                     # Sindhi and nukta letters; the nukta is a key
            missing.append(c + " " + u.name(c))
    if missing:
        sys.exit("%s: cannot be typed: %s" % (ident, ", ".join(missing)))


def main():
    print("/* Made by tools/make-keyboards.py: do not edit. Rows are \"label\" or \"label|text\"")
    print(" * keys with spaces between them; the first set is the normal one, the second Shift's. */")
    print("static const struct kb_script {")
    print("\tconst char *id, *name, *font;\n\tint rows;\n\tconst char *keys[2][4];\n} kb_scripts[] = {")
    for ident in ORDER:
        if ident in SCRIPTS:
            name, font, block, extra, swaps = SCRIPTS[ident]
            rows = build(name, font, block, extra, swaps)
            check(ident, block, rows)
        else:
            name, font, r = OTHERS[ident]
            rows = [[a.split(), b.split()] for a, b in r]
        print('\t{ "%s", "%s", "%s", %d, {' % (ident, name, font, len(rows)))
        for level in (0, 1):
            keys = ['"%s"' % " ".join(k if label(k) == k else label(k) + "|" + k for k in r[level]) for r in rows]
            print("\t\t{ " + ",\n\t\t  ".join(keys) + " },")
        print("\t} },")
    print("};")


main()
