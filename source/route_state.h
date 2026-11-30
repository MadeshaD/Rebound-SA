#pragma once
struct RouteState {
    float route{},pan{},shadow{};
    Vec lastVisible{},entry{},exit{};
    bool haveVisible{},haveRoute{};
};
