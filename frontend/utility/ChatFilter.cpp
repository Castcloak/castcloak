#include "ChatFilter.hpp"

#include <initializer_list>
#include <regex>
#include <string_view>

namespace {

/* Letters of other scripts and styles that are drawn like Latin ones, folded to lower-case ASCII. */
char32_t Fold(char32_t c)
{
	if (c >= U'A' && c <= U'Z')
		return c + 32;
	if (c >= 0xFF01 && c <= 0xFF5E) /* full width */
		return Fold(c - 0xFEE0);
	if (c >= 0x1D400 && c < 0x1D6A4) /* mathematical alphabets, 26 capitals then 26 small each */
		return U'a' + (c - 0x1D400) % 26;
	static const std::u32string_view from = U"АаВЕеКкМНОоРрСсТтУуХхІіЈјЅѕԁԛԝɡΑΒΕΖΗΙΚΜΝΟοΡΤΥΧαρνłøáàâäåéèêëíìîïóòôöúùûü";
	static const std::string_view to = "aabeekkmhooppccttuuxxiijjssdqwgabezhikmnooptuxapvloaaaaaeeeeiiiioooouuuu";
	const size_t at = from.find(c);
	return at != from.npos && at < to.size() ? (char32_t)to[at] : c;
}

bool Invisible(char32_t c)
{
	return c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) ||
	       (c >= 0x2060 && c <= 0x2064) || c == 0xFEFF || (c >= 0x0300 && c <= 0x036F) ||
	       (c >= 0xE0000 && c <= 0xE007F);
}

void Append(std::string &out, char32_t c)
{
	if (c < 0x80) {
		out += (char)c;
	} else if (c < 0x800) {
		out += {(char)(0xC0 | c >> 6), (char)(0x80 | (c & 63))};
	} else if (c < 0x10000) {
		out += {(char)(0xE0 | c >> 12), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63))};
	} else {
		out += {(char)(0xF0 | c >> 18), (char)(0x80 | (c >> 12 & 63)), (char)(0x80 | (c >> 6 & 63)),
			(char)(0x80 | (c & 63))};
	}
}

std::string Normalize(const std::string &in)
{
	std::string out;
	for (size_t i = 0; i < in.size();) {
		const unsigned char lead = in[i];
		const size_t length = lead < 0x80 ? 1 : lead >> 5 == 6 ? 2 : lead >> 4 == 14 ? 3 : lead >> 3 == 30 ? 4 : 0;
		if (!length || i + length > in.size()) {
			i++;
			continue;
		}
		char32_t c = length == 1 ? lead : lead & (0xFF >> (length + 1));
		for (size_t k = 1; k < length; k++)
			c = c << 6 | (in[i + k] & 63);
		i += length;
		if (!Invisible(c))
			Append(out, Fold(c));
	}
	return out;
}

bool Any(const std::string &text, std::initializer_list<const char *> words)
{
	for (const char *word : words)
		if (text.find(word) != std::string::npos)
			return true;
	return false;
}

bool Match(const std::string &text, const std::regex &pattern)
{
	return std::regex_search(text, pattern);
}
} // namespace

bool ChatFilter::IsScam(const std::string &utf8)
{
	static const std::regex link(
		R"((https?://|www\.|\b[a-z0-9-]+\s?(\.|\(dot\)|\[\.\])\s?(com|net|org|io|xyz|app|live|top|site|online|club|info|finance|fund|gift|pro|vip|cc|me|gg|kr|link|click)\b))");
	static const std::regex contact(R"((\bt\.me/|\bwa\.me/|discord\.(gg|com/invite)|open\.kakao|whats\s?app|telegram|텔레그램|텔레 |카톡|오픈채팅))");
	static const std::regex ask(
		R"((\b(enter|send|verify|validate|share|submit|import|provide|confirm|give|type|paste|dm)\b|입력|보내|인증|알려|제출|공유))");
	static const std::regex caution(R"((\b(never|don'?t|do not|dont|no one|nobody)\b|절대|마세요|하지\s?마|말고))");
	static const std::regex sendBack(
		R"(\bsend\b.*\b(btc|eth|sol|usdt|xrp|bnb|doge|crypto|coins?)\b.*\b(back|double|twice|2x|x2|return|receive|get)\b)");
	static const std::regex doubled(
		R"((\b(double|triple)\s+(your|ur)\s+(btc|eth|sol|usdt|xrp|bnb|crypto|coins?|money|deposit)\b|(두|2|세|3)\s?배로?\s?(돌려|드립|지급|보내)))");

	const std::string text = Normalize(utf8);
	const bool secret = Any(text, {"seed phrase", "seedphrase", "recovery phrase", "secret phrase", "backup phrase",
				       "private key", "mnemonic", "12 words", "24 words", "시드 구문", "시드구문", "복구 구문",
				       "복구구문", "복구키", "복구 키", "개인키", "개인 키", "니모닉"});
	const bool bait = Any(text, {"airdrop", "giveaway", "claim", "free ", "bonus", "presale", "whitelist",
				     "connect wallet", "connect your wallet", "sync your wallet", "validate your wallet",
				     "verify your wallet", "에어드랍", "에어드롭", "무료", "지급", "지갑 연결", "당첨"});
	const bool profit = Any(text, {"signal", "profit", "invest", "trader", "expert", "earn", "recover", "contact",
				       "dm me", "리딩", "수익", "문의", "원금", "종목"});

	if (secret && Match(text, ask) && !Match(text, caution))
		return true;
	if (Match(text, sendBack) || Match(text, doubled) || Any(text, {"리딩방"}))
		return true;
	if (Match(text, link) && (bait || secret))
		return true;
	return Match(text, contact) && (profit || bait);
}

bool ChatFilter::LooksLikeSecret(const std::string &utf8, const std::unordered_set<std::string> &seedWords)
{
	int run = 0, solid = 0;
	std::string word;
	for (const char raw : Normalize(utf8) + " ") {
		const unsigned char c = raw;
		solid = isalnum(c) ? solid + 1 : 0;
		if (solid >= 40) /* key or long address */
			return true;
		if (c >= 'a' && c <= 'z') {
			word += (char)c;
		} else if (!word.empty()) {
			run = seedWords.count(word) ? run + 1 : 0;
			if (run >= 6)
				return true;
			word.clear();
		}
	}
	return false;
}
