// Psion SIBO art: every key against its machine's keyboard matrix, names and tooltips, window
// sizes, hit testing at 1x and 2x with the keyboard shown and hidden, and held keys. With an output
// folder it also writes previews of every variant at 1x and 2x, shown and hidden.
#include "SiboControls.h"
#include "SiboWindowFit.h"
#include <SDL_image.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
int failures=0;
#define CHECK(c, ...) do { if(!(c)) {++failures;std::fprintf(stderr,"FAIL %s:%d: ",__FILE__,__LINE__);std::fprintf(stderr,__VA_ARGS__);std::fputc('\n',stderr);} } while(0)

struct Image {
    SDL_Surface* surface;
    SDL_Renderer* renderer;
    Image(int w, int h) {
        surface=SDL_CreateRGBSurfaceWithFormat(0,w,h,32,SDL_PIXELFORMAT_RGBA32);
        renderer=SDL_CreateSoftwareRenderer(surface);
        assert(surface && renderer);
        SDL_SetRenderDrawColor(renderer,26,26,28,255);
        SDL_RenderClear(renderer);
    }
    ~Image() {SDL_DestroyRenderer(renderer);SDL_FreeSurface(surface);}
    const Uint8* pixel(int x, int y) const {return static_cast<const Uint8*>(surface->pixels)+y*surface->pitch+x*4;}
    void save(const std::string& path) {
        SDL_RenderPresent(renderer);
        if(IMG_SavePNG(surface,path.c_str())!=0) {std::fprintf(stderr,"%s: %s\n",path.c_str(),IMG_GetError());std::exit(1);}
    }
};

// Pixels that differ inside r, and outside r grown by margin.
std::pair<int,int> diff(const Image& a, const Image& b, const SDL_Rect& r, int margin) {
    int changed=0,stray=0;
    const SDL_Rect near{r.x-margin,r.y-margin,r.w+2*margin,r.h+2*margin};
    for(int y=0;y<a.surface->h;++y)for(int x=0;x<a.surface->w;++x) {
        if(std::memcmp(a.pixel(x,y),b.pixel(x,y),3)==0)continue;
        const SDL_Point p{x,y};
        if(SDL_PointInRect(&p,&r))++changed;
        else if(!SDL_PointInRect(&p,&near))++stray;
    }
    return {changed,stray};
}

// Switches per column from MAME's input ports: psion3a, psion3c, psion3/pocketbk (ESC as column
// 10), siena (column 0 bit 9 is an unknown, no key) and psionwa/psionwamx.
std::vector<unsigned> expectedMasks(SiboVariant v) {
    switch(v) {
        case SiboVariant::series3a: case SiboVariant::pocketBook2: return {0x7ff,0x7fe,0x6ff,0x0fe,0x0ff,0x0fe,0x07e,0x17e};
        case SiboVariant::series3c: case SiboVariant::series3mx: return {0x7ff,0x7fe,0x7ff,0x0fe,0x0ff,0x0fe,0x07e,0x17e};
        case SiboVariant::series3: case SiboVariant::pocketBook1: return {0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x87,0x3,0x7,0x1};
        case SiboVariant::siena: return {0x1ff,0x3ff,0x3ff,0x2ff,0x2ff,0x3ff,0x3ff,0x2ff};
        case SiboVariant::workaboutLaser: case SiboVariant::workabout: return {0x17f,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f};
        case SiboVariant::workaboutMx: return {0xff,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f};
    }
    return {};
}
// Spot checks by name from the same input ports.
struct Spot { const char* name; int column, row; };
std::vector<Spot> spots(SiboVariant v) {
    switch(v) {
        case SiboVariant::series3a: return {{"enter",0,0},{"psion",0,7},{"system",1,10},{"esc",7,8},{"diamond",4,7},{"help",3,2},{"word",2,10}};
        case SiboVariant::pocketBook2: return {{"acorn",0,7},{"desktop",1,10},{"cards",0,10},{"write",2,10},{"schedule",1,9},{"abacus",0,8},{"esc",7,8}};
        case SiboVariant::series3c: case SiboVariant::series3mx: return {{"jotter",2,8},{"sheet",0,8},{"menu",5,7},{"up",7,5}};
        case SiboVariant::series3: return {{"esc",10,0},{"psion",6,4},{"capsLock",4,1},{"system",9,0},{"world",8,1},{"tab",7,7},{"calc",9,2}};
        case SiboVariant::pocketBook1: return {{"acorn",6,4},{"desktop",9,0},{"key1",9,2},{"key2",7,2},{"calc",8,1},{"abacus",9,1},{"cards",7,0}};
        case SiboVariant::siena: return {{"onClear",0,8},{"irSend",1,8},{"irReceive",2,8},{"off",5,7},{"fn",1,7},{"psion",2,7},{"system",7,9},{"esc",6,8}};
        case SiboVariant::workabout: return {{"onEsc",0,8},{"contrast",6,6},{"backlight",7,6},{"psion",3,0},{"off",6,5},{"enter",1,4}};
        case SiboVariant::workaboutLaser: return {{"0",1,5},{"8",7,4},{"9",0,5},{"scanLeft",3,5},{"scanRight",4,5}};
        case SiboVariant::workaboutMx: return {{"onEsc",0,7},{"contrast",6,6},{"backlight",7,6}};
    }
    return {};
}

void checkMatrix(SiboVariant v) {
    const auto& art=siboArt(v);
    const char* name=siboVariantName(v);
    const auto want=expectedMasks(v);
    std::vector<unsigned> got(want.size(),0);
    std::set<std::string> names;
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        CHECK(names.insert(k.name).second,"%s: %s twice",name,k.name);
        CHECK(k.column>=0 && size_t(k.column)<want.size() && k.row>=0 && k.row<11,"%s: %s off the matrix (%d,%d)",name,k.name,k.column,k.row);
        if(k.column<0 || size_t(k.column)>=want.size() || k.row<0)continue;
        CHECK(!(got[k.column]&(1u<<k.row)),"%s: %s shares (%d,%d)",name,k.name,k.column,k.row);
        got[k.column]|=1u<<k.row;
        CHECK(*siboKeyTooltip(k) || *k.legend,"%s: %s has no tooltip",name,k.name);
        if(k.mark==SiboMark::brand)
            CHECK(std::strcmp(k.tooltip,siboAcorn(v) ? "Acorn key" : "Psion key")==0,"%s: brand tooltip %s",name,k.tooltip);
        CHECK(k.bounds.w>0 && k.bounds.h>0,"%s: %s has no bounds",name,k.name);
    }
    for(size_t c=0;c<want.size();++c)CHECK(got[c]==want[c],"%s: column %zu has %#x, matrix %#x",name,c,got[c],want[c]);
    for(const auto& s:spots(v)) {
        const int i=siboKeyIndex(v,s.name);
        CHECK(i>=0,"%s: no %s",name,s.name);
        if(i>=0)CHECK(art.keys[i].column==s.column && art.keys[i].row==s.row,"%s: %s at (%d,%d), want (%d,%d)",name,s.name,
                      art.keys[i].column,art.keys[i].row,s.column,s.row);
    }
    CHECK(art.count<=128,"%s: %zu keys",name,art.count);
}

void checkLayout(SiboVariant v, bool keyboard, float scale) {
    const char* name=siboVariantName(v);
    const auto fit=siboWindowFit(v,keyboard);
    const auto size=siboDeviceSize(keyboard,v);
    CHECK(fit.width==size.x && fit.height==size.y,"%s %s: fit %dx%d, size %dx%d",name,keyboard ? "shown" : "hidden",fit.width,fit.height,size.x,size.y);
    const auto l=siboDeviceLayout(keyboard,scale,v);
    const auto& g=siboGeometry(v);
    // The LCD keeps its pixel aspect.
    const float lcd=float(g.lcd.w)/g.lcd.h,pixels=float(g.lcdPixelsWidth)/g.lcdPixelsHeight;
    CHECK(std::fabs(lcd-pixels)<0.02f*pixels,"%s: LCD aspect %.3f, pixels %.3f",name,lcd,pixels);
    CHECK(std::abs(l.screen.w-int(std::lround(g.lcd.w*scale)))<=1,"%s: screen %d wide at %.0fx",name,l.screen.w,scale);
    const auto& art=siboArt(v);
    int reachable=0;
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        const SDL_Rect r=siboKeyRect(l,k);
        if(!keyboard && k.app==SiboApp::none) {CHECK(r.w==0,"%s hidden: %s still shows",name,k.name);continue;}
        CHECK(r.w>0,"%s %.0fx: %s outside the view",name,scale,k.name);
        if(r.w<=0)continue;
        ++reachable;
        const int hit=siboKeyAt(l,r.x+r.w/2,r.y+r.h/2);
        CHECK(hit==int(i),"%s %.0fx %s: centre of %s hits %d",name,scale,keyboard ? "shown" : "hidden",k.name,hit);
        // Keys must not overlap.
        for(size_t j=0;j<i;++j) {
            const SDL_Rect o=siboKeyRect(l,art.keys[j]);
            SDL_Rect both;
            if(o.w>0 && SDL_IntersectRect(&r,&o,&both))CHECK(both.w<=1 || both.h<=1,"%s: %s overlaps %s",name,k.name,art.keys[j].name);
        }
        if(k.lower.w>0) {
            const SDL_Rect lo=siboKeyLowerRect(l,k);
            CHECK(siboKeyAt(l,lo.x+lo.w/2,lo.y+lo.h/2)==int(i),"%s: lower half of %s",name,k.name);
        }
    }
    if(!keyboard)CHECK(reachable==(siboFamily(v)==SiboFamily::workabout ? 0 : int(siboAppStrip(v).w>0 ? (siboAppStrip(v).w-8)/(siboFamily(v)==SiboFamily::siena ? 58 : 57) : 0)),
                       "%s hidden: %d keys",name,reachable);
    CHECK(siboKeyAt(l,l.screen.x+l.screen.w/2,l.screen.y+l.screen.h/2)==-1,"%s: LCD hits a key",name);
    CHECK(siboKeyAt(l,l.body.x+1,l.body.y+1)==-1,"%s: corner hits a key",name);
}

void checkHeld(SiboVariant v, const char* outDir) {
    const char* name=siboVariantName(v);
    const auto l=siboDeviceLayout(true,1,v);
    const int W=l.body.x*2+l.body.w,H=l.body.y*2+l.body.h;
    Image plain(W,H),pressed(W,H);
    drawSiboControls(plain.renderer,l,SiboKeysHeld(v));
    const char* key=siboFamily(v)==SiboFamily::workabout ? "k" : "w";
    SiboKeysHeld held(v);
    CHECK(held.Set(key,true),"%s: no %s",name,key);
    drawSiboControls(pressed.renderer,l,held);
    const auto r=siboKeyRect(l,siboArt(v).keys[siboKeyIndex(v,key)]);
    const auto [changed,stray]=diff(plain,pressed,r,3);
    CHECK(changed>20 && stray==0,"%s: holding %s changes %d inside, %d outside",name,key,changed,stray);
    // An application key lights its icon.
    if(siboFamily(v)!=SiboFamily::workabout) {
        Image app(W,H);
        SiboKeysHeld a(v);
        a.Set(siboArt(v).keys[0].name,true);
        drawSiboControls(app.renderer,l,a);
        const auto ra=siboKeyRect(l,siboArt(v).keys[0]);
        const auto [c2,s2]=diff(plain,app,ra,3);
        CHECK(siboArt(v).keys[0].app!=SiboApp::none && c2>20 && s2==0,"%s: app key changes %d inside, %d outside",name,c2,s2);
    }
    if(outDir)pressed.save(std::string(outDir)+"/"+name+"-held.png");
}

void preview(SiboVariant v, bool keyboard, float scale, const char* outDir) {
    const auto l=siboDeviceLayout(keyboard,scale,v);
    Image image(l.body.w,l.body.h);
    drawSiboControls(image.renderer,l,SiboKeysHeld(v));
    // A grey-green LCD with a grid, so it isn't taken for a running guest.
    const SDL_Rect& s=l.screen;
    SDL_SetRenderDrawColor(image.renderer,178,186,170,255);
    SDL_RenderFillRect(image.renderer,&s);
    SDL_SetRenderDrawColor(image.renderer,160,168,152,255);
    for(int i=1;i<12;++i) {SDL_Rect r{s.x+s.w*i/12,s.y,1,s.h};SDL_RenderFillRect(image.renderer,&r);}
    for(int i=1;i<4;++i) {SDL_Rect r{s.x,s.y+s.h*i/4,s.w,1};SDL_RenderFillRect(image.renderer,&r);}
    char file[256];
    std::snprintf(file,sizeof file,"%s/%s-%s-%dx.png",outDir,siboVariantName(v),keyboard ? "keyboard" : "hidden",int(scale));
    image.save(file);
}
}  // namespace

int main(int argc, char** argv) {
    const char* outDir=argc>1 && *argv[1] ? argv[1] : nullptr;
    for(const auto v:siboVariants) {
        checkMatrix(v);
        for(const bool keyboard:{true,false})for(const float scale:{1.f,2.f})checkLayout(v,keyboard,scale);
        checkHeld(v,outDir);
        if(outDir)for(const bool keyboard:{true,false})for(const float scale:{1.f,2.f})preview(v,keyboard,scale,outDir);
    }
    if(failures) {std::fprintf(stderr,"%d failures\n",failures);return 1;}
    std::printf("sibo-art: %zu variants passed\n",std::size(siboVariants));
    return 0;
}
