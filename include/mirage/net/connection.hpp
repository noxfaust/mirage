#pragma once

#include <cstdint>
#include <string>

namespace mirage::net
{

using ConnectionId = std::uint64_t;

struct Send
{
    ConnectionId connection = 0;
    std::string bytes{};
};

}  // namespace mirage::net
