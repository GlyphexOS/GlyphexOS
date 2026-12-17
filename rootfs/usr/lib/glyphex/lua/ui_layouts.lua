--[[
GlyphexOS UI toolkit: keyboard layouts of other languages (used by ui_text.lua).

The keyboard always has the Latin letters; when the language of the system
(Settings > Language & time) has its own, a key switches between the two.
A layout is three rows of keys. `shift` gives what Shift types instead of the
capital letter. `accents`: more characters when a key is held.
]]

local L = {}

local function row(s)
  local t = {}
  for _, c in utf8.codes(s) do if c ~= 32 then t[#t + 1] = utf8.char(c) end end
  return t
end
local function rows(a, b, c) return { row(a), row(b), row(c) } end

L.de = { name = "DE", rows = rows("qwertzuiopü", "asdfghjklöä", "yxcvbnmß"), latin = true }
L.fr = { name = "FR", rows = rows("azertyuiop", "qsdfghjklm", "wxcvbné"), latin = true }
L.es = { name = "ES", rows = rows("qwertyuiop", "asdfghjklñ", "zxcvbnm"), latin = true }
L.sv = { name = "SV", rows = rows("qwertyuiopå", "asdfghjklöä", "zxcvbnm"), latin = true }
L.tr = { name = "TR", rows = rows("qwertyuıopğü", "asdfghjklşi", "zxcvbnmöç"), latin = true, upper = { i = "İ", ["ı"] = "I" } }
L.cs = { name = "CS", rows = rows("qwertzuiop", "asdfghjklů", "yxcvbnmě"), latin = true }

L.ru = { name = "РУ", rows = rows("йцукенгшщзх", "фывапролджэ", "ячсмитьбю"), accents = { ["е"] = { "ё" }, ["ь"] = { "ъ" } } }
L.uk = { name = "УК", rows = rows("йцукенгшщзхї", "фівапролджє", "ячсмитьбюґ"), accents = { ["і"] = { "ї" }, ["г"] = { "ґ" } } }
L.el = { name = "ΕΛ", rows = rows("ςερτυθιοπ", "ασδφγηξκλ", "ζχψωβνμ"),
         accents = { ["α"] = { "ά" }, ["ε"] = { "έ" }, ["η"] = { "ή" }, ["ι"] = { "ί", "ϊ", "ΐ" }, ["ο"] = { "ό" }, ["υ"] = { "ύ", "ϋ", "ΰ" }, ["ω"] = { "ώ" } } }

L.ar = { name = "ع", rows = rows("ضصثقفغعهخحجد", "شسيبلاتنمكط", "ئءؤرىةوزظذ"), rtl = true,
         shift = { ["ا"] = "أ", ["ي"] = "ئ", ["و"] = "ؤ", ["ه"] = "ة", ["ل"] = "لا", ["ت"] = "ـ", ["ض"] = "َ", ["ص"] = "ً", ["ث"] = "ُ", ["ق"] = "ٌ", ["ش"] = "ِ", ["س"] = "ٍ", ["ط"] = "ّ", ["ك"] = "ْ" },
         accents = { ["ا"] = { "أ", "إ", "آ", "ٱ" }, ["ي"] = { "ى", "ئ" }, ["و"] = { "ؤ" }, ["ه"] = { "ة" }, ["."] = { "؟", "؛", "…" }, [","] = { "،" } },
         swap = { [","] = "،" } }
L.fa = { name = "ف", rows = rows("ضصثقفغعهخحجچ", "شسیبلاتنمکگ", "ظطزرذدپوئژ"), rtl = true,
         accents = { ["ا"] = { "آ", "أ", "ء" }, ["ی"] = { "ئ" }, ["ه"] = { "ة" }, ["و"] = { "ؤ" }, ["."] = { "؟", "؛", "‌" }, [","] = { "،" } },
         swap = { [","] = "،" } }
L.he = { name = "א", rows = rows("קראטוןםפ", "שדגכעיחלךף", "זסבהנמצתץ"), rtl = true,
         accents = { ["ש"] = { "שׁ", "שׂ" }, ["ו"] = { "וֹ", "וּ" }, ["'"] = { "׳" }, ["\""] = { "״" } } }

L.hi = { name = "अ", rows = rows("ौैाीूबहगदजड", "ोे्िुपरकतचट", "ंमनवलसयश"),
         shift = { ["ौ"] = "औ", ["ै"] = "ऐ", ["ा"] = "आ", ["ी"] = "ई", ["ू"] = "ऊ", ["ब"] = "भ", ["ह"] = "ङ", ["ग"] = "घ", ["द"] = "ध", ["ज"] = "झ", ["ड"] = "ढ",
                   ["ो"] = "ओ", ["े"] = "ए", ["्"] = "अ", ["ि"] = "इ", ["ु"] = "उ", ["प"] = "फ", ["र"] = "ऋ", ["क"] = "ख", ["त"] = "थ", ["च"] = "छ", ["ट"] = "ठ",
                   ["ं"] = "ँ", ["म"] = "ण", ["न"] = "ञ", ["व"] = "ः", ["ल"] = "ळ", ["स"] = "ष", ["य"] = "ज्ञ", ["श"] = "श्र" } }
L.th = { name = "ก", rows = { { "ๆ", "ไ", "ำ", "พ", "ะ", "ั", "ี", "ร", "น", "ย", "บ", "ล" }, { "ฟ", "ห", "ก", "ด", "เ", "้", "่", "า", "ส", "ว", "ง", "ข" },
                             { "ผ", "ป", "แ", "อ", "ิ", "ื", "ท", "ม", "ใ", "ต" } },
         shift = { ["ๆ"] = "๐", ["ไ"] = "\"", ["ำ"] = "ฎ", ["พ"] = "ฑ", ["ะ"] = "ธ", ["ั"] = "ํ", ["ี"] = "๊", ["ร"] = "ณ", ["น"] = "ฯ", ["ย"] = "ญ", ["บ"] = "ฐ", ["ล"] = "ฅ",
                   ["ฟ"] = "ฤ", ["ห"] = "ฆ", ["ก"] = "ฏ", ["ด"] = "โ", ["เ"] = "ฌ", ["้"] = "็", ["่"] = "๋", ["า"] = "ษ", ["ส"] = "ศ", ["ว"] = "ซ", ["ง"] = "ถ", ["ข"] = "ช",
                   ["ผ"] = "ค", ["ป"] = "ฉ", ["แ"] = "ฮ", ["อ"] = "์", ["ิ"] = "ุ", ["ื"] = "ู", ["ท"] = "จ", ["ม"] = "ฒ", ["ใ"] = "ฬ", ["ต"] = "ฦ" } }
L.ko = { name = "한", rows = rows("ㅂㅈㄷㄱㅅㅛㅕㅑㅐㅔ", "ㅁㄴㅇㄹㅎㅗㅓㅏㅣ", "ㅋㅌㅊㅍㅠㅜㅡ"), hangul = true,
         shift = { ["ㅂ"] = "ㅃ", ["ㅈ"] = "ㅉ", ["ㄷ"] = "ㄸ", ["ㄱ"] = "ㄲ", ["ㅅ"] = "ㅆ", ["ㅐ"] = "ㅒ", ["ㅔ"] = "ㅖ" } }
L.ja = { name = "あ", romaji = true, rows = rows("qwertyuiop", "asdfghjkl", "zxcvbnmー") }

-- ---------------------------------------------------------------- capital letters

local pairs_upper = { ["ß"] = "ẞ", ["ı"] = "I", ["ÿ"] = "Ÿ", ["ς"] = "Σ", ["ά"] = "Ά", ["έ"] = "Έ", ["ή"] = "Ή", ["ί"] = "Ί", ["ό"] = "Ό", ["ύ"] = "Ύ", ["ώ"] = "Ώ", ["ϊ"] = "Ϊ", ["ϋ"] = "Ϋ", ["ґ"] = "Ґ" }
function L.upper(ch)
  if pairs_upper[ch] then return pairs_upper[ch] end
  local ok, c = pcall(utf8.codepoint, ch)
  if not ok or utf8.len(ch) ~= 1 then return ch:upper() end
  if c < 128 then return ch:upper() end
  if c >= 0xE0 and c <= 0xFE and c ~= 0xF7 then return utf8.char(c - 0x20) end
  if c >= 0x100 and c <= 0x17E then
    if (c >= 0x139 and c <= 0x148) or c >= 0x179 then return c % 2 == 0 and utf8.char(c - 1) or ch end
    return c % 2 == 1 and utf8.char(c - 1) or ch
  end
  if c >= 0x3B1 and c <= 0x3C9 then return utf8.char(c - 0x20) end
  if c >= 0x430 and c <= 0x44F then return utf8.char(c - 0x20) end
  if c >= 0x450 and c <= 0x45F then return utf8.char(c - 0x50) end
  if c >= 0x1E00 and c <= 0x1EFF then return c % 2 == 1 and utf8.char(c - 1) or ch end
  return ch
end

-- ---------------------------------------------------------------- Korean: letters to syllables

local function index(s) local t = {} local i = 0 for _, c in utf8.codes(s) do t[utf8.char(c)] = i; i = i + 1 end return t end
local LEAD = index("ㄱㄲㄴㄷㄸㄹㅁㅂㅃㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎ")
local VOWEL = index("ㅏㅐㅑㅒㅓㅔㅕㅖㅗㅘㅙㅚㅛㅜㅝㅞㅟㅠㅡㅢㅣ")
local TAIL = index(" ㄱㄲㄳㄴㄵㄶㄷㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅄㅅㅆㅇㅈㅊㅋㅌㅍㅎ")
local V2 = { ["ㅗㅏ"] = "ㅘ", ["ㅗㅐ"] = "ㅙ", ["ㅗㅣ"] = "ㅚ", ["ㅜㅓ"] = "ㅝ", ["ㅜㅔ"] = "ㅞ", ["ㅜㅣ"] = "ㅟ", ["ㅡㅣ"] = "ㅢ" }
local T2 = { ["ㄱㅅ"] = "ㄳ", ["ㄴㅈ"] = "ㄵ", ["ㄴㅎ"] = "ㄶ", ["ㄹㄱ"] = "ㄺ", ["ㄹㅁ"] = "ㄻ", ["ㄹㅂ"] = "ㄼ", ["ㄹㅅ"] = "ㄽ", ["ㄹㅌ"] = "ㄾ", ["ㄹㅍ"] = "ㄿ", ["ㄹㅎ"] = "ㅀ", ["ㅂㅅ"] = "ㅄ" }
local TSPLIT = {}
for k, v in pairs(T2) do TSPLIT[v] = { k:sub(1, 3), k:sub(4, 6) } end

local function syllable(s)
  if s.l and s.v then return utf8.char(0xAC00 + (LEAD[s.l] * 21 + VOWEL[s.v]) * 28 + (s.t and TAIL[s.t] or 0)) end
  return s.l or s.v or ""
end
--- One more letter. Returns what replaces the syllable being written (nil: nothing
--- is being written) and the state to go on with.
function L.hangul(st, ch)
  if not LEAD[ch] and not VOWEL[ch] then return nil, nil end
  if not st then
    local n = LEAD[ch] and { l = ch } or { v = ch }
    return ch, n, false
  end
  if VOWEL[ch] then
    if st.t then                                  -- the last consonant begins the next syllable
      local two = TSPLIT[st.t]
      local keep, move = two and two[1] or nil, two and two[2] or st.t
      if not LEAD[move] then return syllable(st) .. ch, { v = ch }, true end
      local first = syllable{ l = st.l, v = st.v, t = keep }
      local n = { l = move, v = ch }
      return first .. syllable(n), n, true
    end
    if st.v then
      local both = V2[st.v .. ch]
      if both then st.v = both return syllable(st), st, true end
      return syllable(st) .. ch, { v = ch }, true
    end
    st.v = ch
    return syllable(st), st, true
  end
  if st.l and st.v and not st.t and TAIL[ch] then st.t = ch return syllable(st), st, true end
  if st.t and T2[st.t .. ch] then st.t = T2[st.t .. ch] return syllable(st), st, true end
  return syllable(st) .. ch, { l = ch }, true
end

-- ---------------------------------------------------------------- Japanese: romaji to hiragana

local KANA = {}
for k, v in ([[a あ i い u う e え o お ka か ki き ku く ke け ko こ sa さ shi し si し su す se せ so そ ta た chi ち ti ち tsu つ tu つ te て to と
na な ni に nu ぬ ne ね no の ha は hi ひ fu ふ hu ふ he へ ho ほ ma ま mi み mu む me め mo も ya や yu ゆ yo よ ra ら ri り ru る re れ ro ろ wa わ wo を nn ん
ga が gi ぎ gu ぐ ge げ go ご za ざ ji じ zi じ zu ず ze ぜ zo ぞ da だ di ぢ du づ de で do ど ba ば bi び bu ぶ be べ bo ぼ pa ぱ pi ぴ pu ぷ pe ぺ po ぽ
kya きゃ kyu きゅ kyo きょ sha しゃ shu しゅ sho しょ sya しゃ syu しゅ syo しょ cha ちゃ chu ちゅ cho ちょ tya ちゃ tyu ちゅ tyo ちょ nya にゃ nyu にゅ nyo にょ
hya ひゃ hyu ひゅ hyo ひょ mya みゃ myu みゅ myo みょ rya りゃ ryu りゅ ryo りょ gya ぎゃ gyu ぎゅ gyo ぎょ ja じゃ ju じゅ jo じょ bya びゃ byu びゅ byo びょ
pya ぴゃ pyu ぴゅ pyo ぴょ fa ふぁ fi ふぃ fe ふぇ fo ふぉ vu ゔ]]):gmatch("(%l+) (%S+)") do KANA[k] = v end
--- pending Latin letters + ch -> what replaces the pending letters, the new pending letters
function L.romaji(pend, ch)
  local s = pend .. ch
  if KANA[s] then return KANA[s], "" end
  if #s >= 2 and s:sub(1, 1) == s:sub(2, 2) and s:match("^[^aeioun]") then return "っ" .. s:sub(2), s:sub(2) end
  if s:match("^n[^aeiouyn]$") then return "ん" .. s:sub(2), s:sub(2) end
  if #s > 3 then return s, "" end
  return s, s
end

return L
