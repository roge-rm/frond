// Psion Series 5, Oregon Osaris and Geofox One art: legend sets against each family's keyboard
// matrix, geometry, printed zones, hit testing, pen mapping, held keys and layouts. With an output
// folder it also writes previews of every variant at 1x and 2x.
#include "DeviceControls.h"
#include "AttentionState.h"
#include "PsionWindowFit.h"
#include <SDL_image.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
struct Image {
    SDL_Surface* surface;
    SDL_Renderer* renderer;
    Image(int w, int h) {
        surface=SDL_CreateRGBSurfaceWithFormat(0,w,h,32,SDL_PIXELFORMAT_RGBA32);
        renderer=SDL_CreateSoftwareRenderer(surface);
        assert(surface && renderer);
        fill({0,0,w,h},26,26,28);
    }
    ~Image() {SDL_DestroyRenderer(renderer);SDL_FreeSurface(surface);}
    void fill(SDL_Rect r, Uint8 red, Uint8 green, Uint8 blue) {
        SDL_SetRenderDrawColor(renderer,red,green,blue,255);
        SDL_RenderFillRect(renderer,&r);
    }
    const Uint8* pixel(int x, int y) const {
        return static_cast<const Uint8*>(surface->pixels)+y*surface->pitch+x*4;
    }
    void save(const std::string& path) {
        SDL_RenderPresent(renderer);
        if(IMG_SavePNG(surface,path.c_str())!=0) {std::fprintf(stderr,"%s: %s\n",path.c_str(),IMG_GetError());std::exit(1);}
    }
};

// Blank LCD for the previews: grey-green with a grid, so it isn't taken for a running guest.
void blankLcd(Image& image, const SDL_Rect& r) {
    image.fill(r,178,186,170);
    for(int i=1;i<12;++i)image.fill({r.x+r.w*i/12,r.y,1,r.h},160,168,152);
    for(int i=1;i<4;++i)image.fill({r.x,r.y+r.h*i/4,r.w,1},160,168,152);
}

void draw(Image& image, const RevoLayout& l, RevoVariant variant, const RevoKeysHeld& held, bool light) {
    drawRevoControls(image.renderer,l,variant,held,light ? AttentionState::red : 0);
    blankLcd(image,l.screen);
}

bool inside(const SDL_Rect& r, int w, int h) {return r.x>=0 && r.y>=0 && r.x+r.w<=w && r.y+r.h<=h;}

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

struct Set { RevoVariant variant; RevoLegends legends; const char* name; };
struct Family {
    RevoFamily family;
    std::vector<Set> sets;
    size_t keys;
    size_t matrix;
    int icons;
    int iconArea;
    // Legend, shifted or Fn differences each later set has against the first, at least.
    int differ;
};

const RevoKeyArt& cap(RevoLegends legends, const char* name) {
    const int i=revoKeyIndex(legends,name);
    assert(i>=0);
    return revoArt(legends).keys[i];
}
bool is(const char* a, const char* b) {return std::strcmp(a,b)==0;}

int familyChecks(const Family& f) {
    const auto& base=revoArt(f.sets[0].legends);
    const auto& g=revoGeometry(f.family);
    for(const auto& set : f.sets) {
        assert(revoFamily(set.variant)==f.family && revoFamily(set.legends)==f.family);
        assert(revoDefaultLegends(set.variant)==set.legends);
        assert(&revoGeometry(set.variant)==&g && &revoGeometry(set.legends)==&g);
        assert(!revoFiveMx(set.variant) && !revoFiveMx(set.legends));
        const auto& art=revoArt(set.legends);
        assert(art.count==base.count);
        int differ=0;
        for(size_t i=0;i<art.count;++i) {
            const auto& a=base.keys[i];const auto& b=art.keys[i];
            assert(is(a.name,b.name) && a.part==b.part && a.row==b.row && a.column==b.column);
            assert(SDL_RectEquals(&a.bounds,&b.bounds) && SDL_RectEquals(&a.lower,&b.lower));
            assert(revoKeyIndex(set.legends,a.name)==int(i));
            if(!is(a.legend,b.legend) || !is(a.upper,b.upper) || !is(a.fn,b.fn) || a.mark!=b.mark)++differ;
        }
        if(&set!=&f.sets[0] && differ<f.differ) {
            std::fprintf(stderr,"%s: %d keys differ from %s\n",set.name,differ,f.sets[0].name);
            return 1;
        }
    }
    assert(base.count==f.keys && base.count<=128);
    std::set<std::pair<int,int>> matrix;
    std::set<std::string> names;
    int icons=0,iconArea=0;
    const SDL_Rect lcd{g.lcdX,g.lcdY,g.lcdWidth,g.lcdHeight};
    for(size_t i=0;i<base.count;++i) {
        const auto& k=base.keys[i];
        assert(names.insert(k.name).second);
        if(k.part==RevoPart::silkscreen) {
            ++icons;
            assert(k.row<0 && inside(k.bounds,g.digitiserWidth,g.digitiserHeight) && !SDL_HasIntersection(&k.bounds,&lcd));
            iconArea+=k.bounds.w*k.bounds.h;
        } else {
            if(k.row>=0)assert(matrix.insert({k.row,k.column}).second);
            const int height=k.part==RevoPart::keyboard ? g.keyboardHeight : g.lidHeight;
            assert(inside(k.bounds,g.bodyWidth,height) && !SDL_HasIntersection(&k.bounds,&g.chargeLight));
            if(k.lower.w>0)assert(inside(k.lower,g.bodyWidth,height) && k.lower.y==k.bounds.y+k.bounds.h);
        }
        for(size_t j=i+1;j<base.count;++j) {
            const auto& b=base.keys[j];
            if(b.part!=k.part)continue;
            for(const auto* r : {&k.bounds,&k.lower})for(const auto* t : {&b.bounds,&b.lower})
                if(r->w>0 && t->w>0 && SDL_HasIntersection(r,t)) {
                    std::fprintf(stderr,"%s overlaps %s\n",k.name,b.name);
                    return 1;
                }
        }
    }
    if(icons!=f.icons || matrix.size()!=f.matrix || iconArea!=f.iconArea) {
        std::fprintf(stderr,"%s: %d icons, %zu matrix places, icon area %d\n",f.sets[0].name,icons,matrix.size(),iconArea);
        return 1;
    }

    // Layouts at several views, keyboard shown and hidden.
    for(const auto& set : f.sets)
    for(auto view : {SDL_Point{1080,2400},SDL_Point{2400,1080},SDL_Point{1920,1080},SDL_Point{g.bodyWidth,g.lidHeight+g.keyboardHeight}}) {
        for(bool keyboard : {true,false}) {
            const auto l=revoLayout(view.x,view.y,keyboard,set.variant);
            const auto& art=revoArt(set.legends);
            assert(l.variant==set.variant && inside(l.body,view.x,view.y));
            assert(l.body.w>=view.x-1 || l.body.h>=view.y-1);
            assert(std::abs(l.screen.w*g.lcdHeight-l.screen.h*g.lcdWidth)<=4*g.lcdWidth);
            SDL_Rect u;
            SDL_UnionRect(&l.panel,&l.screen,&u);assert(SDL_RectEquals(&u,&l.panel));
            SDL_UnionRect(&l.lid,&l.panel,&u);assert(SDL_RectEquals(&u,&l.lid));
            assert(keyboard==(l.keyboard.w>0));
            // Hidden, only the touch panel (and the Series 5's names under it) is left.
            if(!keyboard)assert(l.body.x==l.panel.x && l.body.y==l.panel.y && std::abs(l.body.w-l.panel.w)<=1 && l.body.h>=l.panel.h-1);
            for(size_t i=0;i<art.count;++i) {
                const auto r=revoKeyRect(l,art.keys[i]);
                const bool shown=art.keys[i].part==RevoPart::silkscreen || keyboard;
                assert(shown==(r.w>0));
                if(!shown)continue;
                assert(revoKeyAt(l,r.x+r.w/2,r.y+r.h/2)==int(i));
                int px,py;
                if(art.keys[i].part==RevoPart::silkscreen) {
                    assert(revoPenPoint(l,r.x+r.w/2,r.y+r.h/2,px,py));
                    const SDL_Point pen{px,py};
                    assert(SDL_PointInRect(&pen,&art.keys[i].bounds));
                } else assert(!revoPenPoint(l,r.x+r.w/2,r.y+r.h/2,px,py));
            }
            const int cx=l.screen.x+l.screen.w/2,cy=l.screen.y+l.screen.h/2;
            assert(revoKeyAt(l,cx,cy)<0);
            int px,py;
            assert(revoGuestPen(l,cx,cy,px,py));
            assert(std::abs(px-g.lcdWidth/2)<=2 && std::abs(py-g.lcdHeight/2)<=2);
            assert(revoPenPoint(l,l.panel.x,l.panel.y,px,py) && px==0 && py==0);
            assert(revoPenPoint(l,l.panel.x+l.panel.w-1,l.panel.y+l.panel.h-1,px,py));
            assert(px==g.digitiserWidth-1 && py==g.digitiserHeight-1);
            assert(!revoPenPoint(l,l.panel.x-1,cy,px,py) && !revoPenPoint(l,cx,l.panel.y+l.panel.h,px,py));
        }
    }
    for(float scale : {1.f,2.f}) {
        const auto l=revoDeviceLayout(true,scale,f.sets[0].variant);
        const auto size=revoDeviceSize(true,f.sets[0].variant);
        assert(size.x==g.bodyWidth && size.y==g.lidHeight+g.keyboardHeight);
        const auto hidden=revoDeviceSize(false,f.sets[0].variant);
        assert(hidden.x==g.hidden.w && hidden.y==g.hidden.h && g.hidden.w==g.digitiserWidth);
        assert(l.screen.w==int(g.lcdWidth*scale) && l.screen.h==int(g.lcdHeight*scale));
    }

    // Held keys change the picture near themselves only, at 1x: a sample from each part.
    const auto l=revoDeviceLayout(true,1,f.sets[0].variant);
    Image released(l.body.w,l.body.h);
    draw(released,l,f.sets[0].variant,RevoKeysHeld{f.sets[0].legends},false);
    for(size_t i=0;i<base.count;i+=std::max<size_t>(1,base.count/9)) {
        RevoKeysHeld one{f.sets[0].legends};
        assert(one.Set(base.keys[i].name,true) && one.Count()==1);
        Image pressed(l.body.w,l.body.h);
        draw(pressed,l,f.sets[0].variant,one,false);
        SDL_Rect r=revoKeyRect(l,base.keys[i]);
        const auto lower=revoKeyLowerRect(l,base.keys[i]);
        if(lower.w>0)SDL_UnionRect(&r,&lower,&r);
        // An icon's name may be printed just under its area.
        const auto [changed,stray]=diff(released,pressed,r,base.keys[i].part==RevoPart::silkscreen ? r.h : 6);
        if(stray || changed<20) {std::fprintf(stderr,"%s %s held: %d changed, %d stray\n",f.sets[0].name,base.keys[i].name,changed,stray);return 1;}
    }
    // Each legend set draws differently from the first.
    for(size_t s=1;s<f.sets.size();++s) {
        Image other(l.body.w,l.body.h);
        draw(other,revoDeviceLayout(true,1,f.sets[s].variant),f.sets[s].variant,RevoKeysHeld{f.sets[s].legends},false);
        const auto [changed,stray]=diff(released,other,l.body,0);
        if(changed<100 || stray) {std::fprintf(stderr,"%s: %d pixels differ from %s\n",f.sets[s].name,changed,f.sets[0].name);return 1;}
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    const std::string out=argc>1 ? argv[1] : "";
    // The older families keep their geometry.
    assert(&revoGeometry(RevoVariant::revo)==&revoGeometryRevo && &revoGeometry(RevoVariant::series5mx)==&revoGeometryFiveMx);
    assert(revoFamily(RevoVariant::mc218)==RevoFamily::fiveMx && revoFamily(RevoVariant::psion618c)==RevoFamily::revo);
    assert(revoFamily(RevoLegends::german)==RevoFamily::fiveMx && revoFamily(RevoLegends::us)==RevoFamily::revo);
    // The desktop's window-fit sizes match the renderer's, shown and hidden.
    const std::pair<int,RevoVariant> fits[]={
        {deviceTypeGeofoxOne,RevoVariant::geofox},{deviceTypeOregonOsaris,RevoVariant::osaris},
        {deviceTypePsionSeries5,RevoVariant::series5},{deviceTypePsion5mx,RevoVariant::series5mx},
        {deviceTypePsionMc218,RevoVariant::mc218},{deviceTypePsion5mxPro,RevoVariant::series5mxPro},
        {deviceTypePsionRevo,RevoVariant::revo},{deviceTypePsionRevoPlus,RevoVariant::revoPlus},
        {deviceTypePsionRevo618c,RevoVariant::psion618c}};
    for(const auto& fit : fits)for(bool keyboard : {true,false}) {
        const auto size=revoDeviceSize(keyboard,fit.second);
        const auto hand=psionWindowFit(fit.first,keyboard);
        assert(hand.width==size.x && hand.height==size.y);
    }

    const Family series5{RevoFamily::series5,
        {{RevoVariant::series5,RevoLegends::series5,"series-5-uk"},{RevoVariant::series5German,RevoLegends::series5German,"series-5-german"},
         {RevoVariant::series5Italian,RevoLegends::series5Italian,"series-5-italian"},{RevoVariant::series5Dutch,RevoLegends::series5Dutch,"series-5-dutch"}},
        56+14,56,14,45*245+695*35,1};
    const Family osaris{RevoFamily::osaris,
        {{RevoVariant::osaris,RevoLegends::osaris,"osaris-english"},{RevoVariant::osarisFrench,RevoLegends::osarisFrench,"osaris-french"}},
        53+10,53,10,2*60*200,30};
    const Family geofox{RevoFamily::geofox,
        {{RevoVariant::geofox,RevoLegends::geofox,"geofox-one-uk"},{RevoVariant::geofoxUs,RevoLegends::geofoxUs,"geofox-one-us"}},
        94,93,0,0,4};
    // Every variant's keys have distinct KeyIds.
    for(int v=0;v<=int(RevoVariant::geofoxUs);++v) {
        const auto variant=RevoVariant(v);
        const auto& art=revoArt(revoDefaultLegends(variant));
        std::set<int> ids;
        for(size_t i=0;i<art.count;++i) {
            const KeyId id=revoArtKey(art.keys[i]);
            if(revoFamily(variant)==RevoFamily::geofox)assert(id!=keyInvalid);
            if(id==keyInvalid)continue;
            assert(id>keyInvalid && id<keyIdCount);
            if(!ids.insert(id).second) {std::fprintf(stderr,"variant %d: %s shares its KeyId\n",v,art.keys[i].name);return 1;}
        }
    }
    for(const auto* f : {&series5,&osaris,&geofox})
        if(const int failed=familyChecks(*f))return failed;

    // Series 5: the 5mx's keys on the same matrix places, its own icon bar and the ROMs' legends.
    {
        const auto& s5=revoArt(RevoLegends::series5);
        const auto& mx=revoArt(RevoLegends::series5mx);
        for(size_t i=0;i<s5.count;++i) {
            const auto& k=s5.keys[i];
            if(k.part==RevoPart::silkscreen)continue;
            const auto& m=mx.keys[revoKeyIndex(RevoLegends::series5mx,k.name)];
            assert(m.row==k.row && m.column==k.column && SDL_RectEquals(&m.bounds,&k.bounds) && m.part==k.part);
            if(k.part==RevoPart::keyboard && !is(k.name,"e"))assert(is(m.legend,k.legend) && is(m.upper,k.upper) && is(m.fn,k.fn));
        }
        assert(is(cap(RevoLegends::series5,"e").fn,"") && cap(RevoLegends::series5,"icon-data").mark==RevoMark::data);
        assert(is(cap(RevoLegends::series5,"icon-time").legend,"Time") && is(cap(RevoLegends::series5,"icon-sketch").legend,"Sketch"));
        assert(is(cap(RevoLegends::series5German,"y").legend,"Z") && is(cap(RevoLegends::series5German,"z").legend,"Y"));
        assert(is(cap(RevoLegends::series5German,"e").fn,"\xc2\xb0") && is(cap(RevoLegends::series5German,"dot").legend,","));
        assert(is(cap(RevoLegends::series5German,"comma").legend,".") && is(cap(RevoLegends::series5German,"icon-data").legend,"Daten"));
        assert(is(cap(RevoLegends::series5Italian,"7").upper,"/") && is(cap(RevoLegends::series5Italian,"g").fn,"\xc3\xac"));
        assert(is(cap(RevoLegends::series5Dutch,"icon-extras").legend,"Extra's") && is(cap(RevoLegends::series5Dutch,"q").legend,"Q"));
    }
    // Osaris: the full 7x7 matrix plus the four modifiers, AZERTY on the French set.
    {
        const auto& en=revoArt(RevoLegends::osaris);
        std::set<std::pair<int,int>> grid;
        for(size_t i=0;i<en.count;++i) {
            const auto& k=en.keys[i];
            if(k.row<0)continue;
            assert(k.column>=0 && k.column<8 && k.row<7);
            if(k.column<7)grid.insert({k.column,k.row});
            else assert(k.row<4);
        }
        assert(grid.size()==49);
        assert(cap(RevoLegends::osaris,"esc").row==2 && cap(RevoLegends::osaris,"esc").column==0);
        assert(cap(RevoLegends::osaris,"fn").column==7 && cap(RevoLegends::osaris,"fn").row==3);
        assert(is(cap(RevoLegends::osaris,"7").fn,"\xc2\xa3") && is(cap(RevoLegends::osaris,"i").fn,"\xc3\x97"));
        assert(is(cap(RevoLegends::osarisFrench,"q").legend,"A") && is(cap(RevoLegends::osarisFrench,"a").legend,"Q"));
        assert(is(cap(RevoLegends::osarisFrench,"quote").legend,"M") && is(cap(RevoLegends::osarisFrench,"2").upper,"\xc3\xa9"));
        assert(is(cap(RevoLegends::osarisFrench,"icon-zoom-out").legend,"ZOOM\nARRI\xc3\x88RE"));
    }
    // Geofox One: MAME's 8x12 matrix, everything but the power key on it.
    {
        const auto& uk=revoArt(RevoLegends::geofox);
        for(size_t i=0;i<uk.count;++i) {
            const auto& k=uk.keys[i];
            assert(k.part==RevoPart::keyboard);
            if(is(k.name,"power"))assert(k.row<0 && revoArtKey(k)==keyIdPower);
            else assert(k.column>=0 && k.column<8 && k.row>=0 && k.row<12);
        }
        assert(cap(RevoLegends::geofox,"del").column==7 && cap(RevoLegends::geofox,"del").row==11);
        assert(cap(RevoLegends::geofox,"pad-plus").bounds.h==2*cap(RevoLegends::geofox,"pad-7").bounds.h);
        assert(is(cap(RevoLegends::geofox,"3").upper,"\xc2\xa3") && is(cap(RevoLegends::geofoxUs,"3").upper,"#"));
        assert(is(cap(RevoLegends::geofox,"2").upper,"\"") && is(cap(RevoLegends::geofoxUs,"2").upper,"@"));
        assert(is(cap(RevoLegends::geofoxUs,"hash").legend,"`") && is(cap(RevoLegends::geofoxUs,"quote").upper,"\""));
    }
    std::printf("series 5 art: Series 5, Osaris and Geofox One legend sets, matrix, zones, layouts, pen points and held keys pass\n");
    if(out.empty())return 0;

    // Previews: every variant at 1x and 2x, each family held at 2x and its lid alone.
    struct Preview { const char* name; RevoVariant variant; std::vector<const char*> chord; };
    const std::vector<Preview> previews{
        {"series-5-uk",RevoVariant::series5,{"lshift","q","enter","fn","up","icon-agenda","icon-zoom-in","record"}},
        {"series-5-german",RevoVariant::series5German,{}},{"series-5-italian",RevoVariant::series5Italian,{}},
        {"series-5-dutch",RevoVariant::series5Dutch,{}},
        {"osaris-english",RevoVariant::osaris,{"lshift","q","enter","fn","up","icon-agenda","icon-zoom-in"}},
        {"osaris-french",RevoVariant::osarisFrench,{}},
        {"geofox-one-uk",RevoVariant::geofox,{"lshift","q","enter","fn","up","pad-plus","app-mail","menu","power"}},
        {"geofox-one-us",RevoVariant::geofoxUs,{}}};
    for(const auto& p : previews) {
        const RevoLegends legends=revoDefaultLegends(p.variant);
        for(float scale : {1.f,2.f}) {
            const auto l=revoDeviceLayout(true,scale,p.variant);
            Image image(l.body.w,l.body.h);
            draw(image,l,p.variant,RevoKeysHeld{legends},scale==1 && p.variant==RevoVariant::series5);
            image.save(out+"/"+p.name+(scale==1 ? "-1x.png" : "-2x.png"));
        }
        if(p.chord.empty())continue;
        RevoKeysHeld chord{legends};
        for(const char* name : p.chord)assert(chord.Set(name,true));
        const auto l=revoDeviceLayout(true,2,p.variant);
        Image held(l.body.w,l.body.h);
        draw(held,l,p.variant,chord,false);
        held.save(out+"/"+p.name+"-held-2x.png");
        const auto lid=revoDeviceLayout(false,2,p.variant);
        Image lidOnly(lid.body.w,lid.body.h);
        draw(lidOnly,lid,p.variant,RevoKeysHeld{legends},false);
        lidOnly.save(out+"/"+p.name+"-lid-2x.png");
    }
    std::printf("previews written to %s\n",out.c_str());
    return 0;
}
