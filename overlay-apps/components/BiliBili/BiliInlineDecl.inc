// SPDX-License-Identifier: Apache-2.0
// All fields below belong to the GUI task. The media worker owns the player
// and confirms a stop before a new page may issue any network command.
    void resetInline();
    void pauseInline();
    bool inlineTick();
    bool inlineAction(Action,int);
    bool inlineKey(hosino_button_id_t);
    void inlineFold(bool);
    void inlineStart(bool full);
    void inlineFrame();
    void inlineProgress();
    void inlineStatus(const char *);
    void inlineStop(Action,int);
    void inlineDrain();
    void inlineRelease();
    void inlineAbort();
    lv_obj_t *_inlineStage=nullptr;
    bool _inlineActive=false, _inlineStopping=false, _inlinePaused=false, _inlineRetiring=false;
    bool _inlineAutoResume=false, _inlineFinished=false, _inlineRetry=false;
    Action _inlineNext=Action::Back;
    int _inlineValue=0, _inlineScale=-1;
    unsigned _inlineStopAttempts=0;
    uint32_t _inlineWatchAt=0, _inlineStopAt=0, _inlineStopSerial=0, _inlineRetryAt=0;
    uint32_t _inlineLastFrame=0, _inlineLastPoll=0;
