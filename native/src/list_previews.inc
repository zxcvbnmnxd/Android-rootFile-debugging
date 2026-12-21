    // Keep decoded images on the UI thread. Workers only exchange encoded bytes.
    struct RecentPreview {slint::Image image;uint64_t used;};
    std::map<std::string,RecentPreview> recent_previews;
    uint64_t last_use=0;
    struct PreviewRequest { int index; std::string path,stamp,png; bool small_avif; };
    using Batch=std::vector<PreviewRequest>;
    struct PreviewState {
        std::weak_ptr<slint::VectorModel<Entry>> model;
        std::string device,folder;
        std::set<int> attempted;
        int position=-1, height=0;
        bool idle=false,forward=true;
        std::mutex lock;
        Batch ready;
        std::atomic_bool stop=false;
        std::future<void> worker;
    } preview_left,preview_right;
    const auto preview_file=config.parent_path()/"previews.json";
    if(!ui_test)try {
        auto p=files::load_json(preview_file);
        ui->set_file_previews(p.value("images",true));
        ui->set_video_previews(p.value("videos",false));
        ui->set_preview_quality(std::clamp(p.value("quality",1),0,2));
        ui->set_cache_limit(std::clamp(p.value("limit",2),0,3));
    }catch(...){}
    auto cache_bytes=[&]{
        constexpr uint64_t sizes[]={64,256,512,1024};
        return sizes[std::clamp(ui->get_cache_limit(),0,3)]*1024*1024;
    };
    auto reset_previews=[&](PaneState &pane,PreviewState &state){
        state.stop=true;
        if(state.model.lock()==pane.model)
            for(int i:state.attempted)if(size_t(i)<pane.visible.size())pane.model->set_row_data(i,pane.visible[i]);
        state.attempted.clear();state.position=-1;state.idle=false;
    };
    ui->on_save_previews([&]{
        reset_previews(left,preview_left);reset_previews(right,preview_right);
        if(ui_test)return;
        try{
            files::store_json(preview_file,{{"images",ui->get_file_previews()},{"videos",ui->get_video_previews()},
                {"quality",ui->get_preview_quality()},{"limit",ui->get_cache_limit()}});
            ui->set_cache_size(slint::SharedString(files::volume(thumbs.trim(cache_bytes()))));
        }catch(...){status(3);}
    });
    auto update_previews=[&](bool first,PreviewState &state){
        auto &pane=first?left:right;
        auto id=device(first);
        bool images=ui->get_file_previews() && pane.images;
        bool videos=ui->get_video_previews() && pane.videos;
        if(first)ui->set_left_media(images||videos);else ui->set_right_media(images||videos);
        if(state.model.lock()!=pane.model || state.device!=id || state.folder!=pane.path){
            reset_previews(pane,state);
            state.model=pane.model;state.device=id;state.folder=pane.path;
        }
        if(ui->get_page()!=0 || ui->get_viewing() || ui->get_editing() || ui->get_transferring() ||
           ui->get_device_index()<0 || id.empty() || pane.busy || !pane.model || (!images&&!videos)){
            state.stop=true;
            return;
        }
        int position=int(first?ui->get_left_scroll():ui->get_right_scroll());
        int height=std::max(1,ui->get_viewport_rows());
        int count=int(pane.visible.size());
        int top=std::clamp(-position/44,0,count),end=std::min(count,top+height);
        bool moving=state.position!=-1 && position!=state.position;
        if(moving || state.height!=height){
            state.forward=position<=state.position;
            if(moving && std::abs(state.position-position)>height*44)state.stop=true;
            state.idle=false;
        }
        state.position=position;
        state.height=height;
        if(state.idle)return;
        bool busy=state.worker.valid();
        if(busy && state.worker.wait_for(std::chrono::seconds(0))==std::future_status::ready){
            try{state.worker.get();}catch(...){}
            busy=false;
        }
        Batch ready;
        {std::lock_guard guard(state.lock);ready.swap(state.ready);}
        if(!state.stop)for(auto &item:ready){
            if(item.index>=count)continue;
            state.attempted.insert(item.index);
            if(item.png.empty())continue;
            auto row=pane.visible[item.index];
            auto bytes=std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(item.png.data()),item.png.size());
            row.preview=slint::Image::load_from_data(bytes,"png");
            if(!row.preview.size().width)continue;
            if(!item.stamp.empty()){
                recent_previews.insert_or_assign(item.stamp,RecentPreview{row.preview,++last_use});
                if(recent_previews.size()>160){
                    recent_previews.erase(std::min_element(recent_previews.begin(),recent_previews.end(),
                        [](auto &a,auto &b){return a.second.used<b.second.used;}));
                }
            }
            pane.model->set_row_data(item.index,row);
        }
        // Nearby rows stay bound while scrolling back, without another PNG decode.
        std::erase_if(state.attempted,[&](int i){
            if(i>=top-48 && i<end+48)return false;
            pane.model->set_row_data(i,pane.visible[i]);return true;
        });
        if(busy)return;
        int edge=ui->get_preview_quality()==0?80:ui->get_preview_quality()==2?224:140;
        Batch batch;
        size_t length=0;
        std::vector<int> order;
        for(int i=top;i<end;++i)order.push_back(i);
        if(!moving){
            for(int i=0;i<std::min(24,height);++i){
                int next=end+i,prev=top-1-i;
                if(!state.forward)std::swap(next,prev);
                if(next>=0 && next<count)order.push_back(next);
                if(i<4 && prev>=0 && prev<count)order.push_back(prev);
            }
        }
        for(int index:order){
            if(state.attempted.contains(index))continue;
            auto &row=pane.visible[index];
            if(!((images&&row.kind==1)||(videos&&row.kind==2)))continue;
            std::string name(row.name);
            if(!files::valid_name(name))continue;
            auto path=(row.kind==2?"v":"i")+files::child(pane.path,name);
            std::string stamp;
            if(!std::string_view(row.modified).empty()&&!std::string_view(row.bytes).empty())
                stamp=files::Json::array({"list-v1",key(id),path,edge,std::string(row.modified),std::string(row.bytes)}).dump();
            auto cached=recent_previews.find(stamp);
            if(cached!=recent_previews.end()){
                cached->second.used=++last_use;
                auto copy=row;copy.preview=cached->second.image;
                pane.model->set_row_data(index,copy);state.attempted.insert(index);
                continue;
            }
            length+=path.size();
            auto bytes=std::string(row.bytes);
            bool small_avif=std::string_view(row.extension)=="AVIF" && !bytes.empty() &&
                (bytes.size()<7 || (bytes.size()==7 && bytes<="2097152"));
            batch.push_back({index,std::move(path),std::move(stamp),{},small_avif});
            if(batch.size()==20||length>7000)break;
        }
        if(moving)return;
        if(batch.empty()){state.idle=true;return;}
        state.stop=false;
        state.worker=std::async(std::launch::async,[&thumbs,&state,id,edge,cap=cache_bytes(),items=std::move(batch)]() mutable {
            auto publish=[&](PreviewRequest &item){
                std::lock_guard guard(state.lock);
                state.ready.push_back(std::move(item));
            };
            std::vector<std::string> missing;
            Batch requests;
            for(auto &item:items){
                if(state.stop)return;
                item.png=thumbs.get(item.stamp);
                if(!item.png.empty())publish(item);
                else {missing.push_back(item.path);requests.push_back(std::move(item));}
            }
            if(missing.empty() || state.stop)return;
            auto deliver=[&](size_t i,std::string png){
                if(state.stop||i>=requests.size()||requests[i].index<0)return;
                auto &item=requests[i];
                item.png=std::move(png);
                if(!item.png.empty())thumbs.put(item.stamp,item.png);
                publish(item);item.index=-1;
            };
            try{android_bridge::previews(id,edge,missing,state.stop,deliver);}catch(...){}
            for(size_t i=0;i<requests.size()&&!state.stop;++i){
                auto &item=requests[i];
                if(item.index<0)continue;
                // Small AVIF files can use the desktop decoder if Android lacks support.
                std::string png;
                if(item.small_avif)try{
                    auto cmd="f="+adb::quote(item.path.substr(1))+R"(; [ -f "$f" ] && [ ! -L "$f" ] && head -c 2097153 "$f")";
                    auto raw=adb::run({"-s",id,"exec-out",cmd},nullptr,nullptr,8,{},&state.stop);
                    if(!state.stop && raw.size()<=2097152 && raw.size()>12 && raw.compare(4,4,"ftyp")==0)
                        png=mcp::resize_png(raw,1,edge);
                }catch(...){}
                deliver(i,std::move(png));
            }
            thumbs.trim(cap,true);
        });
    };
    slint::Timer preview_timer;
    if(!ui_test || preview_test)preview_timer.start(slint::TimerMode::Repeated,std::chrono::milliseconds(32),[&]{
        update_previews(true,preview_left);update_previews(false,preview_right);
    });
