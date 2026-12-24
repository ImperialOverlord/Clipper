#include "main.cpp"
#include <cassert>
const int Recorder::NP;
int main(){
    SYSTEMTIME t{2026,12,0,14,5,9,12,0};
    engCommand("profile\tC:\\\\Clips\t138\t0\t0\t0\tApex Legends");
    assert(g_profileGame==L"Apex Legends");
    rememberBufferProfile();
    auto name=clipBase(g_bufferGame,t);
    assert(name==L"Apex Legends_2026-12-14_05-09-12");
    engCommand("profile\t\t0\t0\t0\t0");
    assert(g_profileGame.empty()&&g_bufferGame==L"Apex Legends");
    auto desktop=clipBase(g_profileGame,t);
    assert(desktop==L"Desktop_2026-12-14_05-09-12");
    assert(clipBase(L"Game: A/B",t)==L"Game- A-B_2026-12-14_05-09-12");
    assert(clipTimeOf(desktop+L".mkv")>0);
    assert(clipTimeOf(L"Team_A_"+name+L"_before_restart.mkv")==clipTimeOf(desktop+L".mkv"));
    puts("PASS game naming, profile reset, rescue prefix, invalid characters and timestamp order");
}
