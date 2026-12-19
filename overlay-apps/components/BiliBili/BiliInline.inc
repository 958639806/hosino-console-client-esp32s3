// SPDX-License-Identifier: Apache-2.0
// Read the already-loaded comment page while watching. No second media player,
// worker, frame queue, or HTTP client. Only play/pause/retry/stop commands are
// allowed while inline playback owns the normal Bili worker.
void BiliBili::resetInline() {
    _inlineStage=nullptr;
    _inlineActive=_inlineStopping=_inlinePaused=_inlineAutoResume=false;
    _inlineFinished=_inlineRetry=_inlineRetiring=false;
    _inlineScale=-1; _inlineStopAttempts=0;
    _inlineStopSerial=_inlineWatchAt=_inlineLastFrame=_inlineLastPoll=0;
    _inlineRetryAt=_inlineStopAt=0;
}

void BiliBili::inlineStatus(const char *caption) {
    if(!_detailPill||!_detailPlay) return;
    if(!caption) { lv_obj_add_flag(_detailPill,LV_OBJ_FLAG_HIDDEN); return; }
    auto *text=lv_obj_get_child(_detailPill,1);
    updateText(text,caption);
    lv_obj_remove_flag(_detailPill,LV_OBJ_FLAG_HIDDEN);
}

void BiliBili::inlineProgress() {
    if(!_model||!_playbackSerial||_model->playback_serial!=_playbackSerial||
       _model->media_source!=bili::MediaSource::Video||!_model->selected.cid||
       strcmp(_detailBvid,_model->selected.bvid)) return;
    const auto &m=*_model;
    if(m.media_state==HOSINO_MEDIA_FINISHED) {
        if(!_inlineFinished) recordProgress(true);
        _inlineFinished=true; _resumeCid=m.selected.cid; _resumePosition=0;
    } else if(std::isfinite(m.position)&&m.position>=0&&m.position<=86400&&
              (m.playing||m.paused||m.media_state==HOSINO_MEDIA_PLAYING)) {
        _resumeCid=m.selected.cid; _resumePosition=m.position;
        recordProgress(false);
    }
    // Going back to the introduction must use the new point as well.
    if(_trailSize) {
        auto &route=_trail[_trailSize-1];
        if(route.view==View::Detail&&!strcmp(route.bvid,_detailBvid)) {
            route.resumeCid=_resumeCid; route.resumePosition=_resumePosition;
        }
    }
}

void BiliBili::inlineRelease() {
    if(!_inlineActive) return;
    // Unregister the TE presenter and sever LVGL's borrowed pointer BEFORE
    // giving a displayed decoder slot or fitted buffer back to its owner.
    detachCanvas();
    _canvas=nullptr;
    if(_inlineStage) lv_obj_delete(_inlineStage);
    resetPlayerCommands(0);
    resetInline();
    if(_timer) lv_timer_set_period(_timer,50);
    if(_detailPill) {
        char caption[40]="播放";
        if(_resumePosition>=1) {
            const unsigned seconds=static_cast<unsigned>(_resumePosition);
            snprintf(caption,sizeof(caption),"继续 %u:%02u",seconds/60,seconds%60);
        }
        inlineStatus(caption);
    }
}

void BiliBili::pauseInline() {
    cancelDetailSwipe();
    clearBiliSeed();
    if(!_inlineActive) return;
    inlineProgress();
    // The worker's foreground transition drops queued commands and releases
    // its active player. Queue Stop too, in case the app is resumed before
    // the worker has observed that transition.
    if(_worker) {
        _worker->frames.store(false);
        if(!_inlineStopSerial) {
            bili::Command stop;
            stop.op=bili::Op::Stop; stop.serial=++_nextSerial;
            if(!_worker->submit(stop)) {
                _worker->stop.store(true);
                _loaded=false;
            }
        }
    }
    inlineRelease();
}

bool BiliBili::inlineKey(hosino_button_id_t button) {
    if(!_inlineActive) return false;
    // No shortcut may bypass the stop barrier through direct open()/selectTab().
    switch(_shortcuts.action(button)) {
        case bili::BiliKeyAction::Back: action(Action::Back,0); break;
        case bili::BiliKeyAction::PlayPause: action(Action::Play,0); break;
        case bili::BiliKeyAction::QuickMenu: action(Action::WearMenu,0); break;
        case bili::BiliKeyAction::Search: action(Action::Search,0); break;
        case bili::BiliKeyAction::Danmaku:
        case bili::BiliKeyAction::Rotate: showNotice("请先切换到全屏播放"); break;
        default: break;
    }
    return true;
}

void BiliBili::inlineStart(bool full) {
    if(!_worker||!_model||_view!=View::Comments||_view!=_presentedView||_waitingFor||
       _worker->stop.load()||_model->busy||!_detailBvid[0]||
       strcmp(_detailBvid,_model->selected.bvid)||!_model->selected.cid) {
        showNotice("请等待视频和评论加载完成");
        return;
    }
    if(!full&&(!commentPageCurrent()||!_detailPoster||!_detailPill)) {
        // A failed comment request does not make the normal player unusable.
        full=true;
    }
    if(full&&_trailSize>=sizeof(_trail)/sizeof(_trail[0])) {
        showNotice("浏览层级已满，请先返回一页"); return;
    }
    if(!full) {
        // Keep only the leased thumbnail while waiting for the stream.
        // Rebind before release so the same 115,200 B of PSRAM can become
        // the live RGB565 staging surface, even on a fragmented heap.
        if(_fitCovers[0]&&_coverImages[0]&&_coverCanvases[0]) {
            auto *cover=_coverCanvases[0];
            lv_anim_delete(cover,detailRevealStep);
            lv_obj_set_style_translate_x(cover,0,0);
            lv_obj_set_style_translate_y(cover,0,0);
            detailNativeCover();
            clearFitCover(0);
        }
        _inlineStage=panel(_detailPoster,0,0,_width,DetailOpen,0,0x090b10);
        lv_obj_add_flag(_inlineStage,LV_OBJ_FLAG_HIDDEN);
        _canvas=lv_canvas_create(_inlineStage);
        if(!_canvas) {
            lv_obj_delete(_inlineStage); _inlineStage=nullptr;
            showNotice("预览内存不足，请点右上角全屏"); return;
        }
        lv_obj_remove_flag(_canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_canvas_set_buffer(_canvas,&_placeholder,1,1,LV_COLOR_FORMAT_RGB565);
        lv_obj_center(_canvas);
        lv_obj_set_width(_detailPill,164);
        lv_obj_set_width(lv_obj_get_child(_detailPill,1),116);
        lv_obj_center(_detailPill);
        _inlineActive=true;
        _detailBookmarkDirty=false;
    }
    bili::Command cmd;
    cmd.op=bili::Op::Play; cmd.position=_resumePosition;
    cmd.cid=_resumeCid?_resumeCid:_model->selected.cid;
    copyText(cmd.bvid,sizeof(cmd.bvid),_detailBvid);
    if(!send(cmd)) { if(!full) inlineRelease(); return; }
    _rotation=0; _videoScale=HOSINO_VIDEO_FIT;
    if(full) { open(View::Player); return; }
    _inlineWatchAt=lv_tick_get();
    _inlineLastFrame=_inlineWatchAt;
    _inlineRetryAt=_inlineWatchAt;
    _fitMemoryFailed=false;
    _canvasWidth=_canvasHeight=0;
    _rebuild=false;
    if(_timer) { lv_timer_set_period(_timer,16); lv_timer_ready(_timer); }
    foldBiliDetail(false);
    inlineStatus("准备中");
}

void BiliBili::inlineFold(bool compact) {
    if(!_inlineActive||_inlineStopping) return;
    if(compact) {
        _inlineAutoResume=!_inlinePaused;
        _inlinePaused=true;
        inlineStatus("继续播放");
    } else if(_inlineAutoResume) {
        _inlinePaused=false;
        _inlineAutoResume=false;
    }
}

bool BiliBili::inlineAction(Action a,int value) {
    if(a==Action::Login||a==Action::Logout||a==Action::Settings||a==Action::Save||
       a==Action::Home||a==Action::Profile) clearBiliSeed();
    if(!_inlineActive) {
        if(_view==View::Detail&&a==Action::InteractionAsk&&value==static_cast<int>(Interaction::Follow)) {
            if(!_waitingFor&&_model&&_model->account==bili::AccountState::SignedIn&&
               !strcmp(_model->selected.bvid,_detailBvid)&&_model->selected.author_mid&&
               _model->selected.author_mid!=_model->mid) {
                // The normal confirmation page still gates every write.
                char mid[25];
                snprintf(mid,sizeof(mid),"%llu",static_cast<unsigned long long>(_model->selected.author_mid));
                confirmInteraction(Interaction::Follow,nullptr,mid);
            }
            return true;
        }
        if(a==Action::ExpandVideo) {
            if(_view==View::Comments) inlineStart(true);
            else if(_view==View::Detail&&!_waitingFor) action(Action::Play,0);
            return true;
        }
        if(_view!=View::Comments||a!=Action::Play) return false;
        inlineStart(false);
        return true;
    }
    if(_inlineStopping) {
        if(a==Action::Back) {
            _inlineNext=Action::Back; _inlineValue=0;
            if(lv_tick_elaps(_inlineStopAt)>1300) inlineAbort();
        }
        return true;
    }
    if(a==Action::Play||a==Action::Pause) {
        const bool ended=_model&&_model->playback_serial==_playbackSerial&&
            (_model->media_state==HOSINO_MEDIA_FINISHED||_model->media_state==HOSINO_MEDIA_ERROR);
        if(_detailFolded[1]||ended) {
            foldBiliDetail(false); _inlinePaused=false;
            if(ended) _inlineRetry=true;
        } else _inlinePaused=!_inlinePaused;
        _inlineAutoResume=false;
        if(_timer) lv_timer_ready(_timer);
    } else inlineStop(a,value);
    return true;
}

void BiliBili::inlineStop(Action a,int value) {
    if(!_inlineActive||_inlineStopping) return;
    _inlineStopping=true; _inlineNext=a; _inlineValue=value;
    _inlineStopAt=_inlineRetryAt=lv_tick_get(); _inlineStopAttempts=0;
    _inlineStopSerial=0;
    inlineProgress();
    inlineStatus("正在停止");
    if(_timer) lv_timer_ready(_timer);
}

void BiliBili::inlineAbort() {
    // A missed acknowledgement or repeated transport close failure must not
    // trap Back. The retired worker is the only one allowed to clean up its
    // old session; ensureWorker() will not replace it until done is true.
    if(_worker) {
        _worker->frames.store(false);
        _worker->foreground.store(false);
        _worker->stop.store(true);
    }
    const bool leave=_inlineNext==Action::Back;
    inlineRelease(); _inlineRetiring=true; _loaded=false; _waitingFor=0; _rebuild=true;
    if(leave) {
        if(!returnPage(false,true)) { _view=View::Home; _page=1; }
    }
    showNotice("正在结束播放，请稍后重试");
}

void BiliBili::inlineDrain() {
    if(!_worker||!_model) { inlineAbort(); return; }
    const auto &m=*_model;
    const uint32_t now=lv_tick_get();
    if(_inlineStopSerial&&m.completed_serial>=_inlineStopSerial&&!m.busy) {
        if(!m.playback_serial&&m.media_state==HOSINO_MEDIA_STOPPED&&!m.playing&&!m.paused) {
            if(presentationBusy(_body)) return;
            const auto next=_inlineNext;
            const int value=_inlineValue;
            inlineRelease();
            _revision=m.revision;
            action(next,value);
            if(next==Action::Back&&_view==View::Detail&&_detailOffset==_width) _pageSlide=0;
            return;
        }
        _inlineStopSerial=0;
        _inlineRetryAt=now+160;
    }
    if(lv_tick_elaps(_inlineStopAt)>16000||(!_inlineStopSerial&&_inlineStopAttempts>=3)) {
        inlineAbort(); return;
    }
    if(_inlineStopSerial||!reached(now,_inlineRetryAt)) return;
    bili::Command stop;
    stop.serial=_nextSerial+1; stop.op=bili::Op::Stop;
    if(!_worker->submit(stop)) { _inlineRetryAt=now+75; return; }
    _inlineStopSerial=_nextSerial=stop.serial;
    ++_inlineStopAttempts;
}


void BiliBili::inlineFrame() {
    if(!_canvas||!_inlineStage||!_worker||_detailFolded[1]||_inlineStopping||
       _detailHeight<DetailOpen||_worker->pending.load(std::memory_order_relaxed)<0) return;
    if(xSemaphoreTake(_worker->mutex,0)!=pdTRUE) return;
    const int slot=_worker->pending;
    if(slot<0||slot>1||!_worker->pixels[slot]) {
        xSemaphoreGive(_worker->mutex); return;
    }
    const unsigned sw=_worker->width[slot],sh=_worker->height[slot];
    if(!sw||!sh||sw>480||sh>480) {
        _worker->pending=-1; xSemaphoreGive(_worker->mutex); return;
    }
    // As in the full-screen path, the control task may exchange the other
    // decoder slot immediately; the newly adopted slot remains pinned.
    _worker->displayed=slot; _worker->pending=-1;
    auto *pixels=_worker->pixels[slot];
    xSemaphoreGive(_worker->mutex);

    constexpr unsigned W=320,H=180;
    unsigned w=sw,h=sh;
    int scale=LV_SCALE_NONE;
    if(sw!=W||sh!=H) {
        // Choose a multiple of eight without stretching or cropping. For
        // example, a native 480x270 stream maps to exactly 320x180.
        const unsigned fitW=std::min(W,sw*H/sh)&~7u;
        const unsigned fitH=(fitW*sh+sw/2)/sw;
        if(fitW>=32&&fitH&&fitH<=H&&!_fitMemoryFailed) {
            if(!_fitBuffer) _fitBuffer=static_cast<FitBuffer *>(
                heap_caps_calloc(1,sizeof(FitBuffer),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
            if(_fitBuffer&&!_fitBuffer->pixels) {
                _fitBuffer->pixels=static_cast<uint8_t *>(heap_caps_aligned_alloc(
                    64,W*H*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
                if(_fitBuffer->pixels) _fitBuffer->capacity=W*H*2;
            }
            if(!_fitBuffer||!_fitBuffer->pixels) _fitMemoryFailed=true;
        }
        if(fitW>=32&&fitH&&fitH<=H&&_fitBuffer&&_fitBuffer->pixels&&_fitBuffer->capacity>=W*H*2) {
            auto *out=reinterpret_cast<uint16_t *>(_fitBuffer->pixels);
            auto &tmp=_fitBuffer->rows;
            const auto *source=reinterpret_cast<const uint16_t *>(pixels);
            if(sw==480&&sh==270) {
                // For this 3:2 conversion, the two closest pixel centres
                // always land in columns/rows 0 and 2 of each 3x3 group.
                // Preserve the exact sampling rule without an indirect map.
                for(unsigned y=0;y<180;y+=2) {
                    const auto *a=source+(y/2)*3*480;
                    const auto *b=a+2*480;
                    for(unsigned x=0;x<320;x+=2,a+=3,b+=3) {
                        out[x]=a[0]; out[x+1]=a[2];
                        out[x+320]=b[0]; out[x+321]=b[2];
                    }
                    out+=640;
                }
            } else {
                for(unsigned x=0;x<fitW;++x) tmp.x_index[x]=((2*x+1)*sw)/(2*fitW);
                for(unsigned y=0;y<fitH;++y) {
                    const auto *src=source+((2*y+1)*sh/(2*fitH))*sw;
                    for(unsigned x=0;x<fitW;++x) out[x]=src[tmp.x_index[x]];
                    out+=fitW;
                }
            }
            w=fitW; h=fitH; pixels=_fitBuffer->pixels;
        } else {
            // The source stays pinned, so LVGL can scale directly when there
            // is not enough external RAM for a second 115,200-byte surface.
            scale=std::min<uint32_t>(1024,hosino_video_scale_256(HOSINO_VIDEO_FIT,sw,sh,W,H));
        }
    }
    const bool first=_inlineScale<0;
    const bool layout=_canvasWidth!=static_cast<int>(w)||_canvasHeight!=static_cast<int>(h)||_inlineScale!=scale;
    _inlineLastFrame=lv_tick_get();
    if(!layout&&scale==LV_SCALE_NONE&&_framePresenter&&_framePresenter(_canvas,pixels)) return;
    if(layout&&_framePresenter) _framePresenter(_canvas,nullptr);
    lv_canvas_set_buffer(_canvas,pixels,w,h,LV_COLOR_FORMAT_RGB565);
    if(layout) {
        _canvasWidth=w; _canvasHeight=h; _inlineScale=scale;
        lv_obj_set_size(_canvas,w,h);
        lv_image_set_pivot(_canvas,w/2,h/2);
        lv_image_set_scale(_canvas,scale);
        lv_obj_center(_canvas);
        lv_obj_remove_flag(_inlineStage,LV_OBJ_FLAG_HIDDEN);
        // One short reveal for the first video frame. No transparent layer
        // remains once it ends; TE can resume normal direct presentation.
        if(first&&scale==LV_SCALE_NONE&&_coverImages[0]) {
            lv_anim_t reveal;
            lv_anim_init(&reveal);
            lv_anim_set_var(&reveal,_canvas);
            lv_anim_set_values(&reveal,112,255);
            lv_anim_set_duration(&reveal,105);
            lv_anim_set_path_cb(&reveal,lv_anim_path_ease_out);
            lv_anim_set_exec_cb(&reveal,[](void *target,int32_t opacity) {
                auto *canvas=static_cast<lv_obj_t *>(target);
                lv_obj_set_style_image_opa(canvas,static_cast<lv_opa_t>(opacity),0);
                lv_obj_set_style_bg_opa(lv_obj_get_parent(canvas),opacity==255?LV_OPA_COVER:LV_OPA_TRANSP,0);
            });
            if(!lv_anim_start(&reveal)) {
                lv_obj_set_style_image_opa(_canvas,LV_OPA_COVER,0);
                lv_obj_set_style_bg_opa(_inlineStage,LV_OPA_COVER,0);
            }
        }
    }
}

bool BiliBili::inlineTick() {
    if(_inlineRetiring) {
        // The old worker still reports ready while its audio lease is closing.
        // Never feed that stale snapshot back into the startup refresh path.
        if(!_worker||_worker->stop.load()) {
            if(_rebuild&&mayRebuild(presentationBusy(_body))) render();
            return true;
        }
        _inlineRetiring=false;
    }
    if(!_inlineActive) return false;
    if(!_worker||_worker->stop.load()||!_model||_view!=View::Comments||
       _presentedView!=View::Comments||!_detailHero||!_detailPlay||!_canvas) {
        inlineAbort(); return true;
    }
    const uint32_t now=lv_tick_get();
    if(_inlineStopping||lv_tick_elaps(_inlineLastPoll)>=45) {
        _inlineLastPoll=now;
        // While we own this page the only worker snapshots are playback
        // updates; the page-indexed comments cannot change under the pointer.
        if(_worker->copy(*_model)) _revision=_model->revision;
    }
    if(_inlineStopping) { inlineDrain(); return true; }
    const auto &m=*_model;
    if(!_playbackSerial||m.playback_serial!=_playbackSerial) {
        if(lv_tick_elaps(_inlineWatchAt)>12000) inlineStop(Action::Refresh,0);
        return true;
    }
    if(m.media_source!=bili::MediaSource::Video||strcmp(_detailBvid,m.selected.bvid)) {
        inlineStop(Action::Refresh,0); return true;
    }
    if(_controlSerial&&m.completed_serial>=_controlSerial&&!m.busy) _controlSerial=0;
    const bool failed=m.media_state==HOSINO_MEDIA_ERROR;
    const bool finished=m.media_state==HOSINO_MEDIA_FINISHED;
    if(finished&&!_inlineFinished) inlineProgress();
    if(failed&&m.error[0]&&strcmp(_noticeText,m.error)) showNotice(m.error);
    if(!m.busy&&!_controlSerial&&reached(now,_inlineRetryAt)) {
        const bool toggle=_inlinePaused!=m.paused&&!failed&&!finished&&
            (m.playing||m.paused||m.media_state==HOSINO_MEDIA_OPENING);
        if((_inlineRetry&&(failed||finished))||toggle) {
            bili::Command ctl;
            ctl.op=_inlineRetry?bili::Op::Retry:bili::Op::Pause;
            ctl.playback_serial=_playbackSerial;
            ctl.serial=_nextSerial+1;
            if(_worker->submit(ctl)) {
                _controlSerial=_nextSerial=ctl.serial;
                if(_inlineRetry) {
                    _inlineRetry=false; _inlineFinished=false;
                    _inlineWatchAt=_inlineLastFrame=now;
                    showNotice("");
                }
            }
            _inlineRetryAt=now+100;
        }
    }
    if(!_inlinePaused&&!failed&&!finished) inlineFrame();
    if(!_detailFolded[1]) detailProgress(m.position,m.duration);
    const char *caption=nullptr;
    if(failed) caption="重试";
    else if(finished) caption="重新播放";
    else if(_inlinePaused||_detailFolded[1]) caption="继续播放";
    else if(m.media_state==HOSINO_MEDIA_OPENING||_inlineScale<0||m.paused) caption="准备中";
    else if(lv_tick_elaps(_inlineLastFrame)>2500) caption="缓冲中";
    inlineStatus(caption);
    return true;
}

