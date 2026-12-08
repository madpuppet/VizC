#pragma once
#include "Token.h"
#include <string>
#include <vector>

namespace viz {

class Lexer {
public:
    Lexer(const std::string& src, Diagnostics& diag) : src_(src), diag_(diag) {}
    std::vector<Token> tokenize();

private:
    Token next();
    char peek(size_t ahead = 0) const { return pos_ + ahead < src_.size() ? src_[pos_ + ahead] : '\0'; }
    char advance();
    void skipWhitespaceAndComments();
    Token lexNumber();
    Token lexString();
    Token lexIdentOrKeyword();

    const std::string& src_;
    Diagnostics& diag_;
    size_t pos_ = 0;
    SourceLoc loc_;
};

} // namespace viz
