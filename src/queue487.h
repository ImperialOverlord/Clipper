// The same worker lifecycle and cancellation event as the overlay renderer.
static void startSequence487(std::vector<std::wstring> files) {
    for(const auto& p:files) if(p.empty()){
        status(L"Sequence skipped: a queued export failed.");return;
    }
    auto dir=files.front().substr(0,files.front().find_last_of(L"\\/"));
    SYSTEMTIME t; GetLocalTime(&t);
    auto name=fmt(L"Sequence_%04d-%02d-%02d_%02d-%02d-%02d",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    auto dst=joinPath(dir,name+L".mkv");
    for(int n=2;GetFileAttributesW(dst.c_str())!=INVALID_FILE_ATTRIBUTES;n++)
        dst=joinPath(dir,name+L"_"+std::to_wstring(n)+L".mkv");
    QItem row;
    row.id=g_qNextId++;row.path=dst;row.state=Q_RUN;row.blur=false;row.note=L"Joining queue";
    {std::lock_guard<std::mutex> lock(g_qMtx);g_queue.push_back(row);}
    g_blendRunning=true;g_runAll=true;g_blendCancel=false;g_blendStopEarly=false;g_qAddedWhileRunning=false;
    status(L"Joining finished exports...");
    g_blendThread=std::thread([files=std::move(files),dst,dir,id=row.id](){
        auto list=joinPath(dir,L".clipper-"+uniqueSaveId()+L".queue");
        bool ok=false;
        if(FILE* f=newOutput(list)){
            ok=true;
            for(const auto& path:files){
                auto line=utf8(path)+"\n";
                if(fwrite(line.data(),1,line.size(),f)!=line.size()){ok=false;break;}
            }
            if(fclose(f)!=0)ok=false;
            if(ok&&!g_blendCancel)ok=compose48(list,dst,0,0,true);else ok=false;
            DeleteFileW(list.c_str());
        }
        {
            std::lock_guard<std::mutex> lock(g_qMtx);
            for(auto i=g_queue.begin();i!=g_queue.end();++i)if(i->id==id){
                if(ok){i->state=Q_IDLE;i->note=L"Sequence saved";i->clipTime=clipTimeOf(dst);g_lastResult=dst;}
                else g_queue.erase(i);
                break;
            }
        }
        if(ok)completedExport(dst);
        auto msg=new std::wstring(ok?L"Sequence saved: "+dst:g_blendCancel?L"Sequence cancelled.":L"Sequence failed. Check the exported files and available disk space.");
        if(!PostMessageW(g_wnd,WM_BLENDDONE,g_blendCancel?1:0,(LPARAM)msg))delete msg;
    });
    refreshQueue();
}
