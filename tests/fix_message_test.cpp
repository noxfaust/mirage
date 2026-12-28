#include <algorithm>

#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

auto soh(std::string text) -> std::string
{
    std::ranges::replace(text, '|', fix::SOH);
    return text;
}

auto bars(std::string text) -> std::string
{
    std::ranges::replace(text, fix::SOH, '|');
    return text;
}

}  // namespace

int main()
{
    using namespace fix;

    {
        Message heartbeat{
            .type = "0",
            .fields = {{49, "MIRAGE"}, {56, "CLIENT"}, {34, "1"}, {52, "20261229-09:00:00.000"}},
        };
        auto bytes = encode("FIX.4.4", heartbeat);
        expect(bars(bytes).starts_with("8=FIX.4.4|9=55|35=0|49=MIRAGE|"), true);
        auto frame = decode(bytes);
        expect(frame.status, FrameStatus::OK);
        expect(frame.consumed, bytes.size());
        expect(frame.begin_string, std::string("FIX.4.4"));
        expect(frame.message.type, std::string("0"));
        expect(find(frame.message, 56), std::optional<std::string_view>("CLIENT"));
        expect(find_int(frame.message, 34), std::optional<std::int64_t>(1));
        expect(find(frame.message, 999), std::optional<std::string_view>());
    }

    // checksum computed by hand
    {
        auto bytes = soh("8=FIX.4.2|9=5|35=0|10=161|");
        expect(decode(bytes).status, FrameStatus::OK);
        expect(decode(soh("8=FIX.4.2|9=5|35=0|10=162|")).status, FrameStatus::GARBLED);
    }

    {
        auto one = encode("FIX.4.4", {.type = "0"});
        auto two = encode("FIX.4.4", {.type = "1", .fields = {{112, "X"}}});
        auto stream = one + two;
        for (std::size_t n = 0; n < one.size(); ++n)
        {
            expect(decode(std::string_view(stream).substr(0, n)).status, FrameStatus::INCOMPLETE);
        }
        auto first = decode(stream);
        expect(first.consumed, one.size());
        auto second = decode(std::string_view(stream).substr(first.consumed));
        expect(second.message.type, std::string("1"));
    }

    {
        auto good = encode("FIX.4.4", {.type = "0"});
        auto stream = "junk" + std::string(1, SOH) + good;
        auto frame = decode(stream);
        expect(frame.status, FrameStatus::GARBLED);
        expect(decode(std::string_view(stream).substr(frame.consumed)).status, FrameStatus::OK);
        expect(decode(soh("8=FIX.4.4|9=4|35=0|10=000|")).status, FrameStatus::GARBLED);
        expect(decode(soh("8=FIX.4.4|9=xx|35=0|10=000|")).status, FrameStatus::GARBLED);
    }

    {
        expect(format_price(12505, 2), std::string("125.05"));
        expect(format_price(5, 2), std::string("0.05"));
        expect(format_price(-150, 2), std::string("-1.50"));
        expect(format_price(42, 0), std::string("42"));
        expect(parse_price("125.05", 2), std::optional<Price>(12505));
        expect(parse_price("125.050", 2), std::optional<Price>(12505));
        expect(parse_price("125", 2), std::optional<Price>(12500));
        expect(parse_price("-1.5", 2), std::optional<Price>(-150));
        expect(parse_price("125.051", 2), std::optional<Price>());
        expect(parse_price("12a", 2), std::optional<Price>());
        expect(parse_price("", 2), std::optional<Price>());
        expect(parse_price(".5", 2), std::optional<Price>());
    }

    expect(format_time(1'767'000'000'123'000'000), std::string("20251229-09:20:00.123"));
    std::println("fix message tests passed");
}
