#pragma once

namespace mirage::detail
{

template <typename... Fs>
struct Overloaded : Fs...
{
    using Fs::operator()...;
};

}  // namespace mirage::detail
