// Shared scene key: FNV-1a over the UTF-16 path (same as overlay_windows.go).
static std::wstring scene48(const std::wstring& path) {
    wchar_t root[32768];
    DWORD n=GetEnvironmentVariableW(L"CLIPPER_SCENES",root,32768);
    if (!n || n>=32768) return {};
    uint64_t h=14695981039346656037ULL;
    for (wchar_t c:path) h=(h^uint16_t(c))*1099511628211ULL;
    return std::wstring(root)+L"\\"+std::to_wstring(h)+L".json";
}
static bool compose48(const std::wstring& scene,const std::wstring& video,double start,double mb,bool sequence=false) {
    wchar_t app[32768];
    DWORD n=GetEnvironmentVariableW(L"CLIPPER_APP",app,32768);
    if(!n || n>=32768) return false;
    std::wstring line=L"\""+std::wstring(app)+(sequence?L"\" --queue487 \"":L"\" --compose48 \"")+scene+L"\" \""+video+L"\" "+std::to_wstring(std::max(0.,start))+L" "+std::to_wstring(mb);
    STARTUPINFOW si{}; si.cb=sizeof(si); PROCESS_INFORMATION pi{};
    if(!CreateProcessW(app,line.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)) return false;
    CloseHandle(pi.hThread);
    while(WaitForSingleObject(pi.hProcess,100)==WAIT_TIMEOUT) {
        if(g_blendCancel) {
            // The helper owns the partial file. Signal cooperative cancellation.
            HANDLE ev=OpenEventW(EVENT_MODIFY_STATE,FALSE,(L"Local\\ClipperStop48-"+std::to_wstring(pi.dwProcessId)).c_str());
            if(ev){SetEvent(ev);CloseHandle(ev);}
        }
    }
    DWORD rc=1; GetExitCodeProcess(pi.hProcess,&rc); CloseHandle(pi.hProcess);
    return rc==0;
}
