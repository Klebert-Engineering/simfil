#include "simfil/token.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

using namespace simfil;

static auto getFirstType(std::string_view input)
{
    auto tokens = tokenize(input).value();
    REQUIRE(tokens.size() >= 2);

    return tokens.at(0).type;
}

template <class Type>
static auto getFirst(std::string_view input, Token::Type t) -> Type
{
    auto tokens = tokenize(input).value();
    INFO(input);
    REQUIRE(tokens.size() >= 2);
    REQUIRE(tokens.at(0).type == t);

    return std::get<Type>(tokens.at(0).value);
}

static auto asInt(const std::string_view input)   {return getFirst<int64_t>(input, Token::Type::INT);}
static auto asFloat(const std::string_view input) {return getFirst<double>(input, Token::Type::FLOAT);}
static auto asStr(const std::string_view input)   {return getFirst<std::string>(input, Token::Type::STRING);}
static auto asBytes(const std::string_view input) {return getFirst<ByteArray>(input, Token::Type::BYTES);}
static auto asRegexp(const std::string_view input)   {return getFirst<std::string>(input, Token::Type::REGEXP);}
static auto asWord(const std::string_view input)  {return getFirst<std::string>(input, Token::Type::WORD);}
static auto asError(const std::string_view input) {
    auto tokens = tokenize(input);
    INFO("Input: " << input);
    REQUIRE(!tokens.has_value());
    return tokens.error().message;
}

TEST_CASE("Tokenize integers", "[token.integer]") {
    /* Decimal */
    REQUIRE(asInt("0") == 0);
    REQUIRE(asInt("1") == 1);
    REQUIRE(asInt("123456789") == 123456789);

    /* Hex */
    REQUIRE(asInt("0xf123A") == 0xf123a);

    /* Binary */
    REQUIRE(asInt("0b1001011") == 0b1001011);

    /* Invalid */
    REQUIRE(asError("0b12") == "Invalid digit for base at 4");
    REQUIRE(asError("0abc") == "Invalid input at 1 (abc)");
    REQUIRE(asError("0xGZ") == "Invalid input at 2 (GZ)");
    REQUIRE(asError("0x.2") == "Invalid input at 2 (.2)");
    REQUIRE(asError("0x0.2") == "Invalid input at 4 (2)");
}

TEST_CASE("Tokenize floats", "[token.float]") {
    /* Default Format */
    REQUIRE(asFloat("0.") == 0.);
    REQUIRE(asFloat("1.") == 1.);
    REQUIRE(asFloat(".1") == .1);
    REQUIRE(asFloat("123.") == 123.);
    REQUIRE(asFloat(".123") == Catch::Approx(.123));

    /* SCI */
    REQUIRE(asFloat("0.e0") == 0.);
    REQUIRE(asFloat("1.e0") == 1.);
    REQUIRE(asFloat("1.25e") == 1.25);
    REQUIRE(asFloat("1.25e+") == 1.25);
    REQUIRE(asFloat(".1e0") == .1);
    REQUIRE(asInt("1e0")    == 1);
    REQUIRE(asFloat("1e1")  == 10.);
    REQUIRE(asFloat("1e-1") == .1);
    REQUIRE(asFloat("1e5")  == 100000.);
    REQUIRE(asFloat("1e+5") == 100000.);
    REQUIRE(asFloat("0.01008") == 0.01008);
    REQUIRE(asFloat("1e309") == std::numeric_limits<double>::infinity());
    REQUIRE(asFloat("1e-999") == 0.);
    REQUIRE(asFloat("2e-324") == 0.);
    REQUIRE(asFloat("3e-324") == std::numeric_limits<double>::denorm_min());
    REQUIRE(asFloat("1.7976931348623157e308") == std::numeric_limits<double>::max());
    REQUIRE(asFloat("1.7976931348623159e308") == std::numeric_limits<double>::infinity());
    REQUIRE(asFloat("1e-5") == 0.00001);
}

TEST_CASE("Tokenize strings", "[token.string]") {
    /* '...' */
    REQUIRE(asStr("''") == "");
    REQUIRE(asStr("'abc'") == "abc");
    REQUIRE(asStr("'\\'abc\\''") == "'abc'");

    /* "..." */
    REQUIRE(asStr("\"\"") == "");
    REQUIRE(asStr("\"abc\"") == "abc");
    REQUIRE(asStr("\"\\\"abc\\\"\"") == "\"abc\"");

    /* r"..." */
    REQUIRE(asStr("r\"\"") == "");
    REQUIRE(asStr("R\"\"") == "");
    REQUIRE(asStr("r\"abc\"") == "abc");
    REQUIRE(asStr("r\"\\\"abc\\\"\"") == "\"abc\"");
    REQUIRE(asStr("r\"\\\\\"\"") == "\\\"");
    REQUIRE(asStr("r\"\\a\"") == "\\a");

    /* r'...' */
    REQUIRE(asStr("r''") == "");
    REQUIRE(asStr("R''") == "");
    REQUIRE(asStr("r'\"'") == "\"");

    /* re'...' */
    REQUIRE(asRegexp("re''") == "");
    REQUIRE(asRegexp("RE''") == "");
    REQUIRE(asRegexp("re'\"'") == "\"");

    /* b'...' */
    REQUIRE(asBytes("b''").bytes == "");
    REQUIRE(asBytes("B''").bytes == "");
    REQUIRE(asBytes("b'abc'").bytes == "abc");
    REQUIRE(asBytes("b'\\'abc\\''").bytes == "'abc'");
    REQUIRE(asBytes("b'\\x41'").bytes == "A");

    /* b"..." */
    REQUIRE(asBytes("b\"\"").bytes == "");
    REQUIRE(asBytes("B\"\"").bytes == "");
    REQUIRE(asBytes("b\"abc\"").bytes == "abc");
    REQUIRE(asBytes("b\"\\\"abc\\\"\"").bytes == "\"abc\"");
    REQUIRE(asBytes("b\"\\x41\"").bytes == "A");
    REQUIRE(asBytes("b\"A\\x00\\xFF\\\"\\\\\"").bytes == std::string{"A\0\xFF\"\\", 5});
    REQUIRE(asError("b\"\\x\"").starts_with("Invalid hex escape sequence"));
    REQUIRE(asError("b\"\\x0\"").starts_with("Invalid hex escape sequence"));
    REQUIRE(asError("b\"\\xGG\"").starts_with("Invalid hex escape sequence"));

    /* Quote mismatch */
    REQUIRE(asError("'abc") == "Quote mismatch at 4");
    REQUIRE(asError("abc'") == "Quote mismatch at 4");
}

TEST_CASE("Tokenize words", "[token.word]") {
    /* Legal characters */
    REQUIRE(asWord("abc")  == "abc");
    REQUIRE(asWord("_abc") == "_abc");
    REQUIRE(asWord("abc0") == "abc0");
    REQUIRE(asWord("$abc") == "$abc");

    /* Escaped characters */
    REQUIRE(asWord("\\0abc") == "0abc");
    REQUIRE(asWord("\\ abc") == " abc");
}

TEST_CASE("Tokenize symbols", "[token.symbol]") {
    /* Some random tokens */
    REQUIRE(getFirstType("_")      == Token::Type::SELF);
    REQUIRE(getFirstType("+")      == Token::Type::OP_ADD);
    REQUIRE(getFirstType("==")     == Token::Type::OP_EQ);
    REQUIRE(getFirstType("=")      == Token::Type::OP_EQ);
    REQUIRE(getFirstType("<")      == Token::Type::OP_LT);
    REQUIRE(getFirstType("< <")    == Token::Type::OP_LT);
    REQUIRE(getFirstType("<<")     == Token::Type::OP_LSHIFT);
    REQUIRE(getFirstType(">>")     == Token::Type::OP_RSHIFT);
    REQUIRE(getFirstType("typeof") == Token::Type::OP_TYPEOF);
}

TEST_CASE("Tokenize symbols", "[token.icase]") {
    /* Test operator (and) for case insensitivity */
    REQUIRE(getFirstType("and") == Token::Type::OP_AND);
    REQUIRE(getFirstType("AND") == Token::Type::OP_AND);
    REQUIRE(getFirstType("And") == Token::Type::OP_AND);
    REQUIRE(getFirstType("AnD") == Token::Type::OP_AND);
}

TEST_CASE("Tokenize mixed", "[token.mixed]") {
    auto tokens = tokenize("1+.0 and true or 'test'").value();
    REQUIRE(tokens.size() == 7 + 1 /*EOF*/);
}

TEST_CASE("Token location", "[token.location]") {
    auto tokens = tokenize("1+.0 and true").value();
    REQUIRE(tokens.size() == 5 + 1 /*EOF*/);

    auto pos = 0;
    REQUIRE(tokens[0].begin == pos); REQUIRE(tokens[0].end == pos+1); pos+=1; /* 1    */
    REQUIRE(tokens[1].begin == pos); REQUIRE(tokens[1].end == pos+1); pos+=1; /* +    */
    REQUIRE(tokens[2].begin == pos); REQUIRE(tokens[2].end == pos+2); pos+=3; /* .0   */
    REQUIRE(tokens[3].begin == pos); REQUIRE(tokens[3].end == pos+3); pos+=4; /* and  */
    REQUIRE(tokens[4].begin == pos); REQUIRE(tokens[4].end == pos+4); pos+=4; /* true */
}

TEST_CASE("Token to string", "[token.to-string]") {
    auto tokens = tokenize("1 1.5 'Æthervial' b'beef' re'.* Familiar' abc ()[]{},:._ * ** "
                           "null true false + - * / % << >> & | ^ ~ not and or "
                           "== != < <= > >= ? # typeof as ...");
    REQUIRE(tokens);

    auto i = 0;
    #define REQUIRE_STR(expr) do { REQUIRE((*tokens)[i].toString() == (expr)); ++i; } while (false)

    REQUIRE_STR("1");
    REQUIRE_STR("1.500000");
    REQUIRE_STR("'Æthervial'");
    REQUIRE_STR("b\"beef\"");
    REQUIRE_STR("re'.* Familiar'");
    REQUIRE_STR("abc");
    REQUIRE_STR("("); REQUIRE_STR(")");
    REQUIRE_STR("["); REQUIRE_STR("]");
    REQUIRE_STR("{"); REQUIRE_STR("}");
    REQUIRE_STR(","); REQUIRE_STR(":");
    REQUIRE_STR("."); REQUIRE_STR("_");
    REQUIRE_STR("*"); REQUIRE_STR("**");
    REQUIRE_STR("null"); REQUIRE_STR("true"); REQUIRE_STR("false");
    REQUIRE_STR("+"); REQUIRE_STR("-"); REQUIRE_STR("*"); REQUIRE_STR("/");
    REQUIRE_STR("%");
    REQUIRE_STR("<<"); REQUIRE_STR(">>"); REQUIRE_STR("&"); REQUIRE_STR("|"); REQUIRE_STR("^"); REQUIRE_STR("~");
    REQUIRE_STR("not"); REQUIRE_STR("and"); REQUIRE_STR("or");
    REQUIRE_STR("=="); REQUIRE_STR("!="); REQUIRE_STR("<");
    REQUIRE_STR("<="); REQUIRE_STR(">"); REQUIRE_STR(">=");
    REQUIRE_STR("?"); REQUIRE_STR("#"); REQUIRE_STR("typeof");
    REQUIRE_STR("as"); REQUIRE_STR("...");
}

TEST_CASE("Byte token roundtrip", "[token.bytes-roundtrip]") {
    auto bytes = ByteArray{std::string{"A\0\xFF\"\\\n\t", 7}};
    Token token(Token::BYTES, bytes, 0, 0);

    auto roundTripped = asBytes(token.toString());
    REQUIRE(roundTripped == bytes);
}
