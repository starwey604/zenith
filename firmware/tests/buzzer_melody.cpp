#include "../Users/tasks/buzzer/melody.hpp"
#include <cstdlib>
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); std::abort(); } } while (0)

struct Output {
    unsigned frequency{}, starts{}, stops{}, longest{};
    void startMusicHz(unsigned f, unsigned duration)
    {
        CHECK(f && duration && duration < 1610);
        if (duration > longest) longest = duration;
        frequency = f;
        ++starts;
    }
    void stop() { frequency = 0; ++stops; }
};

int main()
{
    using namespace melody;
    static_assert(hz(47)==0 && hz(96)==0 && hz(69)==440 && hz(70)==466);
    for (int i=49;i<=95;++i) CHECK(hz(i)>hz(i-1));
    Player player{};
    Output out{};
    player.tick(out,0,Request::None,false);
    CHECK(!player.active && !out.starts);
    Automatic automatic{};
    // 慢上电、四轮未就绪和队列占用均不能提前消耗开机请求。
    for (int i = 0; i < 600; ++i)
        CHECK(automatic.select(Request::None,false,true,Request::None,false) == Request::None);
    CHECK(automatic.select(Request::None,false,true,Request::None,true) == Request::Boot);
    CHECK(automatic.select(Request::None,false,true,Request::None,false) == Request::None);
    CHECK(automatic.select(Request::None,false,true,Request::None,true) == Request::None);
    automatic = {};
    CHECK(automatic.select(Request::Stop,false,true,Request::None,false) == Request::Stop);
    CHECK(automatic.select(Request::None,false,true,Request::None,true) == Request::None);
    automatic = {};
    CHECK(automatic.select(Request::None,true,true,Request::None,false) == Request::Loss);
    CHECK(automatic.select(Request::None,false,true,Request::Loss,true) == Request::Stop);
    automatic = {};
    CHECK(automatic.select(Request::None,false,false,Request::None,false) == Request::None);
    CHECK(automatic.select(Request::None,false,true,Request::None,true) == Request::None);
    automatic = {};
    auto step = [&](unsigned t, bool lost=false, bool sound=true, bool alarm=false, Request manual=Request::None) {
        player.tick(out,t,automatic.select(manual,lost,sound,player.current),alarm);
    };
    step(0);
    CHECK(player.current==Request::Boot && out.frequency==494);
    for (unsigned ms=5;ms<=17275;ms+=5) step(ms);
    CHECK(player.active && out.starts==36 && out.longest>=1590 && !out.frequency);
    step(17280);
    step(18000);
    CHECK(!player.active && out.starts==36);
    step(18005,true);
    CHECK(player.current==Request::Loss && out.frequency==370);
    step(18010,true);
    CHECK(out.starts==37);
    step(18015);
    CHECK(!player.active && !out.frequency);
    automatic = {};
    step(19000);
    step(19300,true);
    CHECK(player.current==Request::Loss);
    step(19305,true,true,true);
    step(19310,true);
    CHECK(!player.active);
    step(19400);
    step(19700,true,false);
    step(19705,true,true);
    CHECK(!player.active);
    step(19800);
    step(20100,true);
    step(20105,true,false);
    CHECK(!player.active);
    automatic = {};
    step(21000,false,true,true);
    step(21005);
    CHECK(!player.active);
    step(21010,false,true,false,Request::Tori);
    CHECK(player.current==Request::Tori && out.frequency==494);
    step(21015,false,true,false,Request::Stop);
    CHECK(!player.active);
    for (auto request : {Request::Low,Request::BadApple,Request::High})
    {
        out = {};
        constexpr auto start = UINT32_MAX - 2000U;
        player.tick(out,start,request,false);
        CHECK(out.frequency==(request==Request::Low ? 185U : request==Request::High ? 740U : 370U));
        for (unsigned t=5;t<20870;t+=5)
        {
            player.tick(out,start+t,Request::None,false);
            if (t==1750) CHECK(out.frequency==(request==Request::Low ? 330U : request==Request::High ? 1319U : 659U));
        }
        CHECK(player.active && out.starts==58);
        player.tick(out,start+20870,Request::None,false);
        CHECK(!player.active && !out.frequency);
    }
    player.tick(out,0,Request::BadApple,false);
    player.tick(out,5,Request::None,true);
    CHECK(!player.active && !out.frequency);
    out.frequency = 880;
    const auto stops = out.stops;
    player.tick(out,10,Request::High,true);
    player.tick(out,15,Request::Stop,true);
    player.tick(out,100,Request::None,false);
    CHECK(out.frequency==880 && out.stops==stops && !player.active);
    player.tick(out,200,Request::Low,false);
    player.tick(out,205,Request::Stop,false);
    CHECK(!player.active && !out.frequency);
    player.tick(out,300,Request::High,false);
    player.tick(out,30000,Request::None,false);
    CHECK(!player.active && !out.frequency);
}
