#pragma once
// maya::AgentWindowScroll — where an AgentWindow is scrolled to. Its own
// header, dependency-free, so a host model can hold one without pulling in
// the widget.

namespace maya {

struct AgentWindowScroll {
    int up    = 0;   // rows scrolled up from the newest; 0 follows the tail
    int total = 0;   // content rows at the last paint
    int max   = 0;   // furthest `up` can go
    int page  = 8;   // rows one PgUp moves
};

}  // namespace maya
