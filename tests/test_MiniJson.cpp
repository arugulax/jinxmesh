#include "util/MiniJson.h"
#include <doctest/doctest.h>

TEST_CASE("JSON text: escapes become UTF-8")
{
    minijson::Value v;
    REQUIRE(minijson::parse("{\"a\": \"Dib\\u00ebr\", \"b\": \"\\u041a\\u0438\\u0457\\u0432\", \"c\": \"\\ud83d\\ude00!\", \"d\": \"\\ud83dx\", \"e\": \"\\u0041\\u20ac\", \"f\": \"\\u0000\"}", v));
    CHECK(v["a"].str() == "Dib\xc3\xabr");
    CHECK(v["b"].str() == "\xd0\x9a\xd0\xb8\xd1\x97\xd0\xb2");
    CHECK(v["c"].str() == "\xf0\x9f\x98\x80!");
    CHECK(v["d"].str() == "?x"); // half a pair
    CHECK(v["e"].str() == "A\xe2\x82\xac");
    CHECK(v["f"].str() == "?");
    CHECK_FALSE(minijson::parse("{\"a\": \"\\u00\"}", v));
    CHECK_FALSE(minijson::parse("\"\\ud83d\\u", v));
}
