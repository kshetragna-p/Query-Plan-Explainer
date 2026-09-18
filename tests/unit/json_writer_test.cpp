#include "json/json_writer.hpp"

#include <gtest/gtest.h>

#include <cmath>

using namespace qpe;

TEST(JsonWriter, EmptyObject) {
    JsonWriter w;
    w.beginObject(); w.endObject();
    EXPECT_EQ(w.str(), "{}");
}

TEST(JsonWriter, EmptyArray) {
    JsonWriter w;
    w.beginArray(); w.endArray();
    EXPECT_EQ(w.str(), "[]");
}

TEST(JsonWriter, FlatObject) {
    JsonWriter w;
    w.beginObject();
    w.field("a", 1);
    w.field("b", "two");
    w.field("c", true);
    w.endObject();
    EXPECT_EQ(w.str(), R"({"a":1,"b":"two","c":true})");
}

TEST(JsonWriter, NestedStructures) {
    JsonWriter w;
    w.beginObject();
    w.key("items");
    w.beginArray();
    w.beginObject(); w.field("x", 1); w.endObject();
    w.beginObject(); w.field("x", 2); w.endObject();
    w.endArray();
    w.endObject();
    EXPECT_EQ(w.str(), R"({"items":[{"x":1},{"x":2}]})");
}

TEST(JsonWriter, NullValue) {
    JsonWriter w;
    w.beginObject(); w.key("n"); w.nullValue(); w.endObject();
    EXPECT_EQ(w.str(), R"({"n":null})");
}

TEST(JsonWriter, EscapesQuotesAndBackslashes) {
    EXPECT_EQ(JsonWriter::escape(R"(say "hi")"), R"(say \"hi\")");
    EXPECT_EQ(JsonWriter::escape(R"(back\slash)"), R"(back\\slash)");
}

TEST(JsonWriter, EscapesControlCharacters) {
    EXPECT_EQ(JsonWriter::escape("a\nb"), "a\\nb");
    EXPECT_EQ(JsonWriter::escape("a\tb"), "a\\tb");
    EXPECT_EQ(JsonWriter::escape("a\rb"), "a\\rb");
    EXPECT_EQ(JsonWriter::escape(std::string("a\x01_b")), "a\\u0001_b");
}

TEST(JsonWriter, PassesThroughUtf8) {
    // Multi-byte sequences must survive byte-for-byte, not get mangled.
    const std::string utf8 = "caf\xc3\xa9";
    EXPECT_EQ(JsonWriter::escape(utf8), utf8);
}

TEST(JsonWriter, NaNAndInfinityBecomeNull) {
    // JSON has no NaN/Infinity literal; emitting one would produce an invalid
    // document that the frontend's parser would reject.
    JsonWriter w;
    w.beginObject();
    w.key("n"); w.value(std::nan(""));
    w.key("i"); w.value(1.0 / 0.0);
    w.endObject();
    EXPECT_EQ(w.str(), R"({"n":null,"i":null})");
}

TEST(JsonWriter, DoubleRoundTrips) {
    JsonWriter w;
    w.beginObject(); w.field("d", 0.1); w.endObject();
    // %.17g guarantees an exact round-trip for IEEE754 doubles.
    EXPECT_NE(w.str().find("0.1"), std::string::npos);
}

TEST(JsonWriter, PrettyPrintingIndents) {
    JsonWriter w(true);
    w.beginObject();
    w.field("a", 1);
    w.endObject();
    EXPECT_NE(w.str().find('\n'), std::string::npos);
    EXPECT_NE(w.str().find("  \"a\""), std::string::npos);
}

TEST(JsonWriter, NegativeAndLargeIntegers) {
    JsonWriter w;
    w.beginObject();
    w.field("neg", static_cast<int64_t>(-42));
    w.field("big", static_cast<int64_t>(9007199254740993LL));
    w.endObject();
    EXPECT_EQ(w.str(), R"({"neg":-42,"big":9007199254740993})");
}

TEST(JsonWriter, KeysAreEscapedToo) {
    JsonWriter w;
    w.beginObject();
    w.field(R"(we"ird)", 1);
    w.endObject();
    EXPECT_EQ(w.str(), R"({"we\"ird":1})");
}
