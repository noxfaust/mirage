#pragma once

namespace mirage::detail
{

// visitor built from lambdas, for std::visit
template <typename... Fs>
struct Overloaded : Fs...
{
    using Fs::operator()...;
};

}  // namespace mirage::detail
