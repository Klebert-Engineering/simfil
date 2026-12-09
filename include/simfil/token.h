// Copyright (c) Navigation Data Standard e.V. - See "LICENSE" file.

#pragma once

#include <vector>
#include <string>
#include <string_view>
#include <variant>
#include <cstdint>
#include <tl/expected.hpp>

#include "simfil/error.h"
#include "simfil/byte-array.h"

namespace simfil
{

/** Parsed token payload with byte offsets into the original query; end is exclusive. */
struct Token
{
    enum Type {
        NIL,           // EOF
        /* Syntax */
        LPAREN,         // (
        RPAREN,         // )
        LBRACK,         // [
        RBRACK,         // ]
        LBRACE,         // {
        RBRACE,         // }
        COMMA,          // ,
        DOT,            // .
        COLON,          // :
        WILDCARD,       // **
        INT,            //
        FLOAT,          //
        STRING,         // [r]"..." or [r]'...'
        BYTES,          // [b]"..." or [b]'...'
        REGEXP,         // A string prefixed by re or RE
        WORD,           //
        SELF,           // _
        /* Constants */
        C_NULL,         // null
        C_TRUE,         // true
        C_FALSE,        // false
        /* Arithmetic */
        OP_ADD,         // +
        OP_SUB,         // -
        OP_TIMES,       // *
        OP_DIV,         // /
        OP_MOD,         // %
        /* Bitwise */
        OP_LSHIFT,      // <<
        OP_RSHIFT,      // >>
        OP_BITAND,      // &
        OP_BITOR,       // |
        OP_BITXOR,      // ^
        OP_BITINV,      // ~
        /* Boolean */
        OP_NOT,         // not
        OP_AND,         // and
        OP_OR,          // or
        OP_EQ,          // ==
        OP_NOT_EQ,      // !=
        OP_LT, OP_LTEQ, // < <=
        OP_GT, OP_GTEQ, // > >=
        OP_BOOL,        // ?
        /* Special */
        OP_LEN,         // #
        /* Path */
        OP_TYPEOF,      // typeof
        /* Cast/Type */
        OP_CAST,        // as
        /* Lists */
        OP_UNPACK,      // ...
    } type;
    std::variant<
        std::monostate,
        std::string,
        ByteArray,
        int64_t,
        double
    > value;
    size_t begin = 0;
    size_t end = 0;

    Token(Type t, size_t begin, size_t end)
        : type(t), begin(begin), end(end)
    {}

    template <class Value>
    Token(Type t, Value&& v, size_t begin, size_t end)
        : type(t), value(std::forward<Value>(v)), begin(begin), end(end)
    {}

    Token(const Token& o) = default;
    Token(Token&&) = default;

    static auto toString(Type) -> std::string;
    auto toString() const -> std::string;

    /** Include the end cursor position so completion still selects a token just typed. */
    auto containsPoint(size_t point) const -> bool;
};

std::ostream& operator<<(std::ostream&, const Token&);

/** Quote string bytes for use as a SIMFIL literal, including embedded quotes and backslashes. */
auto quoteStringLiteral(std::string_view text) -> std::string;

/**
 * Split an expression into tokens. Completion may accept an unfinished final
 * string literal; normal compilation keeps strict quote/escape validation.
 */
auto tokenize(std::string_view expr, bool allowUnfinishedString = false) -> tl::expected<std::vector<Token>, Error>;

}
