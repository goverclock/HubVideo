#pragma once
#include <borealis.hpp>
#include <stb_image.h>
#ifdef USE_WEBP
#include <webp/decode.h>
#endif
#include "utils/hub_media.hpp"
#include "utils/hub_pictures.hpp"

namespace hub {
using PicturePages = std::vector<SharedFile>;
class Reader : public brls::Box {
    struct Job {
        std::atomic<bool> cancelled{false}, done{false};
        std::shared_ptr<unsigned char> pixels;
        int w=0, h=0;
        void decode(const std::vector<unsigned char>& bytes) {
            int channels = 0;
            const int length = static_cast<int>(bytes.size());
            bool standard = stbi_info_from_memory(bytes.data(), length, &w, &h, &channels);
#ifdef USE_WEBP
            if (!standard && !WebPGetInfo(bytes.data(),length,&w,&h)) return;
#else
            if (!standard) return;
#endif
            if (w<=0 || h<=0 || w>16384 || h>16384 || int64_t(w)*h>32000000 || cancelled) return;
            if (standard) {
                pixels.reset(stbi_load_from_memory(bytes.data(),length,&w,&h,&channels,4),stbi_image_free);
            }
#ifdef USE_WEBP
            else pixels.reset(WebPDecodeRGBA(bytes.data(),length,&w,&h),WebPFree);
#endif
            // Bound texture memory independently of the compressed file size.
            while (pixels && (w>3072 || h>3072) && !cancelled) {
                int nw=(w+1)/2, nh=(h+1)/2;
                auto* p=pixels.get();
                for (int y=0;y<nh;++y) for (int x=0;x<nw;++x) {
                    auto* a=p+4*(2*y*w+2*x);
                    auto* b=a+(2*y+1<h ? w*4 : 0);
                    int r=2*x+1<w ? 4 : 0;
                    for (int c=0;c<4;++c) p[4*(y*nw+x)+c]=(a[c]+a[c+r]+b[c]+b[c+r]+2)/4;
                }
                w=nw; h=nh;
            }
        }
    };
    Media media;
    std::shared_ptr<const PicturePages> pages;
    std::shared_ptr<Job> job;
    size_t index;
    PictureViewport viewport;
    uint64_t lastFrame=0;
    int texture=0,iw=0,ih=0;
    bool failed=false;
    uint64_t hintUntil=0;
    void hint(){hintUntil=brls::getCPUTimeUsec()+1800000;}
    void clear() {
        if (job) job->cancelled=true;
        if (texture) nvgDeleteImage(brls::Application::getNVGContext(),texture);
        texture=0;
    }
    void load() {
        clear();
        viewport.reset();
        lastFrame=0;
        failed=false;
        job=std::make_shared<Job>();
        brls::async([task=job, source=media, file=pages->at(index)] {
            if (task->cancelled) return;
            try {
                auto bytes=source.picture(file.name,file.size,task->cancelled);
                if (!task->cancelled) task->decode(bytes);
            } catch (...) { task->pixels.reset(); }
            task->done=true;
        });
    }
    bool turnPage(int delta) {
        if ((delta<0 && index==0) || (delta>0 && index+1==pages->size())) {hint();return true;}
        if (delta<0) --index; else ++index;
        load();
        return true;
    }
public:
    Reader(Media source, std::shared_ptr<const PicturePages> list, size_t start)
        : media(std::move(source)),pages(std::move(list)),index(start) {
        setFocusable(true);
        setHideHighlight(true);
        setHideClickAnimation(true);
        registerAction("",brls::BUTTON_LEFT,[this](brls::View*){return turnPage(-1);},true,false,brls::SOUND_NONE);
        registerAction("",brls::BUTTON_RIGHT,[this](brls::View*){return turnPage(1);},true,false,brls::SOUND_NONE);
        for (auto button : {brls::BUTTON_NAV_UP,brls::BUTTON_NAV_DOWN,brls::BUTTON_NAV_LEFT,brls::BUTTON_NAV_RIGHT})
            registerAction("",button,[](brls::View*){return true;},true,true,brls::SOUND_NONE);
        for (int dir : {-1,1}) {
            registerAction("",dir<0?brls::BUTTON_LT:brls::BUTTON_RT,[this,dir](brls::View*){
                viewport.zoom(dir); hint(); return true;
            },true,true,brls::SOUND_NONE);
            registerAction("",dir<0?brls::BUTTON_LB:brls::BUTTON_RB,[this,dir](brls::View*){
                viewport.rotate(dir); hint(); return true;
            },true,false,brls::SOUND_NONE);
        }
        registerAction("",brls::BUTTON_A,[this](brls::View*){if(failed) load(); else hint();return true;},true);
        registerAction("",brls::BUTTON_B,[](brls::View*) {
            brls::Application::popActivity(brls::TransitionAnimation::NONE);
            return true;
        },true,false,brls::SOUND_BACK);
        load();
    }
    ~Reader() override {clear();}
    void draw(NVGcontext* vg,float x,float y,float width,float height,brls::Style,brls::FrameContext*) override {
        if (job && job->done) {
            iw=job->w; ih=job->h;
            if (job->pixels) texture=nvgCreateImageRGBA(vg,iw,ih,0,job->pixels.get());
            failed=texture<=0;
            job.reset();hint();
        }
        nvgSave(vg);
        nvgBeginPath(vg);nvgRect(vg,x,y,width,height);nvgFillColor(vg,nvgRGB(9,10,13));nvgFill(vg);
        if (texture>0) {
            auto now=brls::getCPUTimeUsec();
            const auto& axes=brls::Application::getControllerState().axes;
            auto frame=viewport.frame(width,height,iw,ih,lastFrame ? (now-lastFrame)*1e-6f : 0.f,
                axes[brls::LEFT_X],axes[brls::LEFT_Y],axes[brls::RIGHT_X],axes[brls::RIGHT_Y]);
            lastFrame=now;
            float w=frame.width,h=frame.height;
            nvgSave(vg);nvgTranslate(vg,x+width/2+frame.x,y+height/2+frame.y);nvgRotate(vg,viewport.turns*1.570796327f);
            auto paint=nvgImagePattern(vg,-w/2,-h/2,w,h,0,texture,1);
            nvgBeginPath(vg);nvgRect(vg,-w/2,-h/2,w,h);nvgFillPaint(vg,paint);nvgFill(vg);nvgRestore(vg);
        }
        if (job || failed || brls::getCPUTimeUsec()<hintUntil) {
            std::string text=std::to_string(index+1)+" / "+std::to_string(pages->size());
            text+=failed ? "    图片读取失败 · A 重试" : job ? "    正在读取…" :
                "    "+std::to_string(viewport.percent())+"%    ← → 翻页    ZL / ZR 缩放    摇杆移动    L / R 旋转";
            float cx=x+width/2,cy=y+height-46;
            nvgFontFaceId(vg,brls::Application::getDefaultFont());nvgFontSize(vg,19);
            nvgTextAlign(vg,NVG_ALIGN_CENTER|NVG_ALIGN_MIDDLE);
            float tw=nvgTextBounds(vg,0,0,text.c_str(),nullptr,nullptr)+44;
            nvgBeginPath(vg);nvgRoundedRect(vg,cx-tw/2,cy-22,tw,44,22);
            nvgFillColor(vg,nvgRGBA(16,19,26,218));nvgFill(vg);
            nvgFillColor(vg,nvgRGB(255,255,255));nvgText(vg,cx,cy,text.c_str(),nullptr);
        }
        nvgRestore(vg);
    }
};

class ReaderActivity : public brls::Activity {
public:
    explicit ReaderActivity(Reader* view) : brls::Activity(view) {}
    bool usesDpadNavigation() const override {return false;}
};
}
