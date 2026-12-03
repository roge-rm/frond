// Psion Revo family art: keys against the Windermere keyboard matrix, icon bar geometry, hit
// testing, pen mapping, held keys, the charge light and the layouts. With an output folder it
// also writes preview PNGs. The same for the Series 5mx family.
#include "DeviceControls.h"
#include "AttentionState.h"
#include "CjkGlyphs.h"
#include <SDL_image.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <utility>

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

void draw(Image& image, const RevoLayout& l, RevoVariant variant, const RevoKeysHeld& held, bool charge) {
    drawRevoControls(image.renderer,l,variant,held,charge ? AttentionState::red : 0);
    blankLcd(image,l.screen);
}

bool inside(const SDL_Rect& r, int w, int h) {return r.x>=0 && r.y>=0 && r.x+r.w<=w && r.y+r.h<=h;}

// Counts pixels that differ between two images inside a set of rectangles and outside a margin.
std::pair<int,int> diff(const Image& a, const Image& b, const SDL_Rect& r, const SDL_Rect& r2, int margin) {
    int changed=0,stray=0;
    SDL_Rect all=r;
    if(r2.w>0)SDL_UnionRect(&all,&r2,&all);
    const SDL_Rect near{all.x-margin,all.y-margin,all.w+2*margin,all.h+2*margin};
    for(int y=0;y<a.surface->h;++y)for(int x=0;x<a.surface->w;++x) {
        if(std::memcmp(a.pixel(x,y),b.pixel(x,y),3)==0)continue;
        const SDL_Point p{x,y};
        if(SDL_PointInRect(&p,&r) || (r2.w>0 && SDL_PointInRect(&p,&r2)))++changed;
        else if(!SDL_PointInRect(&p,&near))++stray;
    }
    return {changed,stray};
}

// The 5mx family: the three legend sets share keys and places, keys sit on the Revo's matrix
// places, the recorder buttons on the dictaphone ones, the icons tile the 695x280 panel round the
// 640x240 LCD, and layouts, pen points, hit testing and held keys work on the wider body.
int fiveMxChecks(const std::string& out) {
    const auto& revo=revoArt(RevoLegends::uk);
    const auto& base=revoArt(RevoLegends::series5mx);
    const auto& g=revoGeometryFiveMx;
    assert(revoDefaultLegends(RevoVariant::series5mx)==RevoLegends::series5mx);
    assert(revoDefaultLegends(RevoVariant::mc218)==RevoLegends::mc218);
    assert(revoDefaultLegends(RevoVariant::series5mxPro)==RevoLegends::german);
    assert(revoDefaultLegends(RevoVariant::series5mxProEnglish)==RevoLegends::series5mx);
    for(auto v : {RevoVariant::series5mx,RevoVariant::mc218,RevoVariant::series5mxPro,RevoVariant::series5mxProEnglish})
        assert(revoFiveMx(v) && &revoGeometry(v)==&revoGeometryFiveMx);
    assert(!revoFiveMx(RevoVariant::revo) && !revoFiveMx(RevoVariant::psion618c));
    assert(base.count==56+14 && base.count<=128);
    for(auto legends : {RevoLegends::mc218,RevoLegends::german}) {
        const auto& art=revoArt(legends);
        assert(art.count==base.count);
        int differ=0;
        for(size_t i=0;i<art.count;++i) {
            const auto& a=base.keys[i];const auto& b=art.keys[i];
            assert(std::strcmp(a.name,b.name)==0 && a.part==b.part && a.row==b.row && a.column==b.column);
            assert(SDL_RectEquals(&a.bounds,&b.bounds) && SDL_RectEquals(&a.lower,&b.lower));
            assert(revoKeyIndex(legends,a.name)==int(i));
            if(std::strcmp(a.legend,b.legend) || std::strcmp(a.upper,b.upper) || std::strcmp(a.fn,b.fn) || a.mark!=b.mark)++differ;
        }
        assert(differ>=(legends==RevoLegends::german ? 30 : 12));
    }
    // German: QWERTZ on the same matrix places.
    {
        const auto& de=revoArt(RevoLegends::german);
        const auto& y=de.keys[revoKeyIndex(RevoLegends::german,"y")];
        const auto& z=de.keys[revoKeyIndex(RevoLegends::german,"z")];
        assert(std::strcmp(y.legend,"Z")==0 && std::strcmp(z.legend,"Y")==0 && y.row==0 && y.column==2 && z.row==5 && z.column==6);
    }
    // The 5mx's UK differences from the Revo's: @ under Fn on 4, ~ shifted and : under Fn on the quote key.
    {
        const auto& four=base.keys[revoKeyIndex(RevoLegends::series5mx,"4")];
        const auto& quote=base.keys[revoKeyIndex(RevoLegends::series5mx,"quote")];
        assert(std::strcmp(four.upper,"$")==0 && std::strcmp(four.fn,"@")==0);
        assert(std::strcmp(quote.upper,"~")==0 && std::strcmp(quote.fn,":")==0);
    }
    {
        const auto& mc218=revoArt(RevoLegends::mc218);
        auto cap=[&](const char* name) -> const RevoKeyArt& {return mc218.keys[revoKeyIndex(RevoLegends::mc218,name)];};
        assert(std::strcmp(cap("4").upper,"^")==0 && std::strcmp(cap("4").fn,"$")==0);
        assert(std::strcmp(cap("2").fn,"@")==0 && std::strcmp(cap("comma").upper,"*")==0);
        assert(std::strcmp(cap("h").fn,"contrast-")==0 && std::strcmp(cap("j").fn,"contrast+")==0);
        assert(std::strcmp(cap("dot").fn,"\xc2\xbf")==0);
    }
    std::set<std::pair<int,int>> matrix;
    std::set<std::string> names;
    int icons=0,iconArea=0;
    const SDL_Rect lcd{g.lcdX,g.lcdY,g.lcdWidth,g.lcdHeight};
    const SDL_Rect panel{g.panelX,g.panelY,g.digitiserWidth,g.digitiserHeight};
    for(size_t i=0;i<base.count;++i) {
        const auto& k=base.keys[i];
        assert(names.insert(k.name).second);
        if(k.part==RevoPart::silkscreen) {
            ++icons;
            assert(k.row<0 && inside(k.bounds,g.digitiserWidth,g.digitiserHeight) && !SDL_HasIntersection(&k.bounds,&lcd));
            iconArea+=k.bounds.w*k.bounds.h;
        } else {
            assert(matrix.insert({k.row,k.column}).second);
            const int r=revoKeyIndex(RevoLegends::uk,k.name);
            if(k.part==RevoPart::keyboard) {
                assert(r>=0 && revo.keys[r].row==k.row && revo.keys[r].column==k.column);
                assert(inside(k.bounds,g.bodyWidth,g.keyboardHeight) && !SDL_HasIntersection(&k.bounds,&g.chargeLight));
                assert(k.bounds.w>=40 && k.bounds.h>=40);
                if(k.lower.w>0)assert(inside(k.lower,g.bodyWidth,g.keyboardHeight) && k.lower.y==k.bounds.y+k.bounds.h);
            } else {
                assert(r<0 && k.part==RevoPart::lid);
                assert(inside(k.bounds,g.bodyWidth,g.lidHeight) && !SDL_HasIntersection(&k.bounds,&panel));
                // A small row in the top bezel above the panel, still a usable size.
                assert(k.bounds.y+k.bounds.h<=g.panelY-3 && k.bounds.w>=24 && k.bounds.h>=16);
            }
        }
        for(size_t j=i+1;j<base.count;++j) {
            const auto& b=base.keys[j];
            if(b.part!=k.part)continue;
            for(const auto* r : {&k.bounds,&k.lower})for(const auto* t : {&b.bounds,&b.lower})
                if(r->w>0 && t->w>0)assert(!SDL_HasIntersection(r,t));
        }
    }
    assert(icons==14 && matrix.size()==56 && iconArea==45*245+695*35);
    auto at=[&](const char* name) {const auto& k=base.keys[revoKeyIndex(RevoLegends::series5mx,name)];return std::pair{k.row,k.column};};
    assert(at("record")==std::pair(6,0) && at("play")==std::pair(6,1) && at("stop")==std::pair(5,7));

    // Layouts at several views, keyboard shown and hidden.
    for(auto variant : {RevoVariant::series5mx,RevoVariant::mc218,RevoVariant::series5mxPro,RevoVariant::series5mxProEnglish})
    for(auto view : {SDL_Point{1080,2400},SDL_Point{2400,1080},SDL_Point{1920,1080},SDL_Point{723,616}}) {
        for(bool keyboard : {true,false}) {
            const auto l=revoLayout(view.x,view.y,keyboard,variant);
            const auto& art=revoArt(revoDefaultLegends(variant));
            assert(l.variant==variant && inside(l.body,view.x,view.y));
            assert(l.body.w>=view.x-1 || l.body.h>=view.y-1);
            assert(std::abs(l.screen.w*3-l.screen.h*8)<=12);
            SDL_Rect u;
            SDL_UnionRect(&l.panel,&l.screen,&u);assert(SDL_RectEquals(&u,&l.panel));
            SDL_UnionRect(&l.lid,&l.panel,&u);assert(SDL_RectEquals(&u,&l.lid));
            assert(keyboard==(l.keyboard.w>0));
            // Hidden, the body is the touch panel alone: no bezel, and the lid's buttons go with it.
            if(!keyboard)assert(l.body.x==l.panel.x && l.body.y==l.panel.y && std::abs(l.body.w-l.panel.w)<=1 && std::abs(l.body.h-l.panel.h)<=1);
            for(size_t i=0;i<art.count;++i) {
                const auto r=revoKeyRect(l,art.keys[i]);
                const bool shown=art.keys[i].part==RevoPart::silkscreen || keyboard;
                assert(shown==(r.w>0));
                if(!shown)continue;
                assert(revoKeyAt(l,r.x+r.w/2,r.y+r.h/2)==int(i));
                const auto lower=revoKeyLowerRect(l,art.keys[i]);
                if(lower.w>0)assert(revoKeyAt(l,lower.x+lower.w/2,lower.y+lower.h/2)==int(i));
                int px,py;
                // Lid buttons are off the touch panel; icons' centres land in their own areas.
                if(art.keys[i].part==RevoPart::lid)assert(!revoPenPoint(l,r.x+r.w/2,r.y+r.h/2,px,py));
                if(art.keys[i].part==RevoPart::silkscreen) {
                    assert(revoPenPoint(l,r.x+r.w/2,r.y+r.h/2,px,py));
                    const SDL_Point pen{px,py};
                    assert(SDL_PointInRect(&pen,&art.keys[i].bounds));
                }
            }
            const int cx=l.screen.x+l.screen.w/2,cy=l.screen.y+l.screen.h/2;
            assert(revoKeyAt(l,cx,cy)<0);
            int px,py;
            assert(revoPenPoint(l,l.panel.x,l.panel.y,px,py) && px==0 && py==0);
            assert(revoPenPoint(l,l.panel.x+l.panel.w-1,l.panel.y+l.panel.h-1,px,py));
            assert(px==g.digitiserWidth-1 && py==g.digitiserHeight-1);
            assert(!revoPenPoint(l,l.panel.x-1,cy,px,py) && !revoPenPoint(l,cx,l.panel.y+l.panel.h,px,py));
        }
    }
    for(float scale : {1.f,2.f}) {
        for(bool keyboard : {true,false}) {
            const auto l=revoDeviceLayout(keyboard,scale,RevoVariant::series5mx);
            const auto size=revoDeviceSize(keyboard,RevoVariant::series5mx);
            assert(keyboard ? size.x==723 && size.y==324+292 : size.x==695 && size.y==280);
            assert(l.screen.w==int(640*scale) && l.screen.h==int(240*scale));
            int px,py;
            assert(revoGuestPen(l,l.screen.x,l.screen.y,px,py) && px==0 && py==0);
            assert(revoGuestPen(l,l.screen.x+l.screen.w-1,l.screen.y+l.screen.h-1,px,py) && px==639 && py==239);
            assert(revoGuestPen(l,l.panel.x,l.panel.y,px,py) && px==-45 && py==-5);
            assert(revoGuestPen(l,l.panel.x+l.panel.w-1,l.panel.y+l.panel.h-1,px,py) && px==649 && py==274);
        }
    }
    {
        DeviceControlView v;v.revo=RevoVariant::mc218;
        assert(deviceControlSize(DeviceControlProfile{},640,240,v).y==324+292);
        v.keyboard=false;
        assert(deviceControlSize(DeviceControlProfile{},640,240,v).y==280);
    }

    // Held keys, icons and buttons change the picture near them only; the variants differ.
    const int W=1140,H=W*(324+292)/723;
    const auto l=revoLayout(W,H,true,RevoVariant::series5mx);
    Image released(W,H);
    draw(released,l,RevoVariant::series5mx,RevoKeysHeld(RevoLegends::series5mx),false);
    for(size_t i=0;i<base.count;++i) {
        RevoKeysHeld one(RevoLegends::series5mx);assert(one.Set(base.keys[i].name,true) && one.Count()==1);
        Image pressed(W,H);
        draw(pressed,l,RevoVariant::series5mx,one,false);
        const auto r=revoKeyRect(l,base.keys[i]);
        const auto [changed,stray]=diff(released,pressed,r,revoKeyLowerRect(l,base.keys[i]),12);
        if(stray || changed<8) {
            std::fprintf(stderr,"5mx %s: %d changed, %d stray\n",base.keys[i].name,changed,stray);
            return 1;
        }
    }
    {
        Image lit(W,H), mains(W,H);
        draw(lit,l,RevoVariant::series5mx,RevoKeysHeld(RevoLegends::series5mx),true);
        drawRevoControls(mains.renderer,l,RevoVariant::series5mx,RevoKeysHeld(RevoLegends::series5mx),AttentionState::green);
        const auto light=revoScaledRect(l,RevoPart::keyboard,g.chargeLight);
        const auto [changed,stray]=diff(released,lit,light,{0,0,0,0},int(l.keyboard.w*10/g.bodyWidth)+2);
        if(stray || changed<8) {std::fprintf(stderr,"5mx charge light: %d changed, %d stray\n",changed,stray);return 1;}
        const auto* green = mains.pixel(light.x+light.w/2, light.y+light.h/2);
        assert(green[1] > green[0]);
    }
    for(auto v : {RevoVariant::mc218,RevoVariant::series5mxPro}) {
        Image other(W,H);
        draw(other,revoLayout(W,H,true,v),v,RevoKeysHeld(revoDefaultLegends(v)),false);
        int changed=0;
        for(int y=0;y<H;++y)for(int x=0;x<W;++x)changed+=std::memcmp(released.pixel(x,y),other.pixel(x,y),3)!=0;
        assert(changed>(v==RevoVariant::mc218 ? W*H/50 : 2000));
    }
    {
        Image pro(W,H);
        const auto v=RevoVariant::series5mxProEnglish;
        const auto layout=revoLayout(W,H,true,v);
        draw(pro,layout,v,RevoKeysHeld(revoDefaultLegends(v)),false);
        // UK caps and touch controls, with the Pro's memory size on the lid's strip.
        const auto badge=revoScaledRect(layout,RevoPart::lid,{g.panelX+6,7,30,12});
        const auto [changed,stray]=diff(released,pro,badge,{0,0,0,0},2);
        assert(changed>8 && stray==0);
    }
    std::printf("5mx art: %zu keys, buttons and icons, legend sets, matrix, geometry, layouts, pen points and held keys pass\n",base.count);
    if(out.empty())return 0;

    // Previews: each variant open and with the keyboard hidden, a held chord, and the keyboards at 2x.
    struct Preview { const char* name; RevoVariant variant; };
    for(const auto& p : {Preview{"series-5mx",RevoVariant::series5mx},Preview{"mc218",RevoVariant::mc218},
                         Preview{"series-5mx-pro",RevoVariant::series5mxPro},
                         Preview{"series-5mx-pro-english",RevoVariant::series5mxProEnglish}}) {
        const auto legends=revoDefaultLegends(p.variant);
        {
            const int w=1520,h=w*(324+292)/723;
            Image image(w,h);
            draw(image,revoLayout(w,h,true,p.variant),p.variant,RevoKeysHeld(legends),false);
            image.save(out+"/"+p.name+".png");
        }
        {
            const int w=1520,h=w*(324+292)/723;
            Image image(w,h);
            RevoKeysHeld chord(legends);
            for(const char* name : {"lshift","q","enter","fn","up","icon-agenda","icon-zoom-in","play"})chord.Set(name,true);
            draw(image,revoLayout(w,h,true,p.variant),p.variant,chord,true);
            image.save(out+"/"+p.name+"-held.png");
        }
        {
            const int w=1920,h=1080;
            Image image(w,h);
            draw(image,revoLayout(w,h,false,p.variant),p.variant,RevoKeysHeld(legends),false);
            image.save(out+"/"+p.name+"-lid-only.png");
        }
        {
            const int w=2*723,h=2*292;
            Image image(w,h);
            RevoLayout k{{0,0,w,h},{0,0,0,0},{0,0,0,0},{0,0,0,0},{0,0,w,h},p.variant};
            drawRevoControls(image.renderer,k,p.variant,RevoKeysHeld(legends),false);
            image.save(out+"/"+p.name+"-keyboard-2x.png");
        }
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    const std::string out=argc>1 ? argv[1] : "";
    const auto& uk=revoArt(RevoLegends::uk);
    const auto& us=revoArt(RevoLegends::us);

    // Both legend sets list the same keys in the same places; US differs on eight caps, as a US Mako
    // prints them.
    assert(uk.count==us.count && uk.count<=128);
    int differ=0;
    for(size_t i=0;i<uk.count;++i) {
        const auto& a=uk.keys[i];const auto& b=us.keys[i];
        assert(std::strcmp(a.name,b.name)==0 && a.part==b.part && a.row==b.row && a.column==b.column);
        assert(SDL_RectEquals(&a.bounds,&b.bounds) && a.lower.w==b.lower.w);
        if(std::strcmp(a.legend,b.legend) || std::strcmp(a.upper,b.upper) || std::strcmp(a.fn,b.fn))++differ;
    }
    assert(differ==8);
    for(size_t i=0;i<us.count;++i) {
        const std::string name=us.keys[i].name;
        if(name=="comma") assert(std::strcmp(us.keys[i].upper,"?")==0);
        if(name=="dot") assert(std::strcmp(us.keys[i].upper,"'")==0);
        if(name=="l") assert(*us.keys[i].fn==0);
        if(name=="tab") assert(*us.keys[i].legend==0 && us.keys[i].mark==RevoMark::tab && std::strcmp(us.keys[i].fn,"Caps")==0);
    }
    assert(revoDefaultLegends(RevoVariant::revo)==RevoLegends::uk && revoDefaultLegends(RevoVariant::revoPlus)==RevoLegends::uk);
    assert(revoDefaultLegends(RevoVariant::mako)==RevoLegends::us && revoDefaultLegends(RevoVariant::psion618c)==RevoLegends::us);

    // 53 keys, one per matrix place: 8 columns of 7 rows less the 5mx's three dictaphone keys.
    // The 14 icons are off the matrix. Names unique.
    std::set<std::string> names;
    std::set<std::pair<int,int>> matrix;
    int icons=0;
    for(size_t i=0;i<uk.count;++i) {
        const auto& k=uk.keys[i];
        assert(names.insert(k.name).second);
        assert(revoKeyIndex(RevoLegends::uk,k.name)==int(i) && revoKeyIndex(RevoLegends::us,k.name)==int(i));
        if(k.part==RevoPart::silkscreen) {++icons;assert(k.row<0 && k.column<0 && *k.legend);continue;}
        assert(k.row>=0 && k.row<7 && k.column>=0 && k.column<8);
        assert(matrix.insert({k.row,k.column}).second);
    }
    assert(icons==14 && matrix.size()==53);
    for(auto unused : {std::pair{6,0},std::pair{6,1},std::pair{5,7}})assert(!matrix.count(unused));
    // Legends outside ASCII are only the four symbols the art draws itself.
    const std::set<std::string> symbols{"\xc2\xa3","\xe2\x82\xac","\xc3\x97","\xc3\xb7"};
    for(const auto* art : {&uk,&us})
        for(size_t i=0;i<art->count;++i)
            for(const char* text : {art->keys[i].legend,art->keys[i].upper,art->keys[i].fn})
                for(const char* p=text;*p;) {
                    const auto c=static_cast<unsigned char>(*p);
                    if(c<0x80) {++p;continue;}
                    const size_t len=c>=0xe0 ? 3 : 2;
                    assert(symbols.count(std::string(p,len)));
                    p+=len;
                }

    // Keys inside the keyboard without overlapping; icons inside the digitiser, off the LCD,
    // tiling the strip left of it and the row under it.
    const SDL_Rect lcd{revoLcdX,revoLcdY,480,160};
    int iconArea=0;
    for(size_t i=0;i<uk.count;++i) {
        const auto& a=uk.keys[i];
        const bool keys=a.part==RevoPart::keyboard;
        const int w=keys ? revoBodyWidth : revoDigitiserWidth,h=keys ? revoKeyboardHeight : revoDigitiserHeight;
        assert(inside(a.bounds,w,h) && a.bounds.w>=24 && a.bounds.h>=(keys ? 24 : 20));
        if(a.lower.w>0)assert(keys && inside(a.lower,w,h) && a.lower.y==a.bounds.y+a.bounds.h);
        if(keys)assert(!SDL_HasIntersection(&a.bounds,&revoChargeLight));
        else {assert(!SDL_HasIntersection(&a.bounds,&lcd));iconArea+=a.bounds.w*a.bounds.h;}
        for(size_t j=i+1;j<uk.count;++j) {
            const auto& b=uk.keys[j];
            if(b.part!=a.part)continue;
            for(const auto* r : {&a.bounds,&a.lower})for(const auto* s : {&b.bounds,&b.lower})
                if(r->w>0 && s->w>0)assert(!SDL_HasIntersection(r,s));
        }
    }
    assert(iconArea==41*165+revoDigitiserWidth*38);

    // Layouts: centred, inside the view, filling one side, the LCD 3:1 in the panel, every key
    // and icon hit at its centre, the LCD hitting nothing, pen points in digitiser units.
    for(auto view : {SDL_Point{1080,2400},SDL_Point{2400,1080},SDL_Point{1920,1080},SDL_Point{800,600},SDL_Point{551,494}}) {
        for(bool keyboard : {true,false}) {
            const auto l=revoLayout(view.x,view.y,keyboard);
            assert(inside(l.body,view.x,view.y));
            assert(std::abs(2*l.body.x+l.body.w-view.x)<=1 && std::abs(2*l.body.y+l.body.h-view.y)<=1);
            assert(l.body.w>=view.x-1 || l.body.h>=view.y-1);
            assert(std::abs(l.screen.w-3*l.screen.h)<=3);
            SDL_Rect u;
            SDL_UnionRect(&l.panel,&l.screen,&u);assert(SDL_RectEquals(&u,&l.panel));
            SDL_UnionRect(&l.lid,&l.panel,&u);assert(SDL_RectEquals(&u,&l.lid));
            assert(keyboard==(l.keyboard.w>0));
            if(keyboard)assert(l.keyboard.y==l.lid.y+l.lid.h && l.keyboard.y+l.keyboard.h==l.body.y+l.body.h);
            else {
                // Hidden, only the touch panel and the strip of names under it are left.
                assert(l.body.x==l.panel.x && l.body.y==l.panel.y && std::abs(l.body.w-l.panel.w)<=1);
                assert(std::abs(l.body.h-l.panel.h*224/revoDigitiserHeight)<=2);
            }
            for(size_t i=0;i<uk.count;++i) {
                const auto r=revoKeyRect(l,uk.keys[i]);
                const bool shown=uk.keys[i].part==RevoPart::silkscreen || keyboard;
                assert(shown==(r.w>0));
                if(!shown)continue;
                assert(revoKeyAt(l,r.x+r.w/2,r.y+r.h/2)==int(i));
                const auto lower=revoKeyLowerRect(l,uk.keys[i]);
                if(lower.w>0)assert(revoKeyAt(l,lower.x+lower.w/2,lower.y+lower.h/2)==int(i));
            }
            const int cx=l.screen.x+l.screen.w/2,cy=l.screen.y+l.screen.h/2;
            assert(revoKeyAt(l,cx,cy)<0);
            int px,py;
            assert(revoPenPoint(l,cx,cy,px,py));
            assert(std::abs(px-(revoLcdX+240))<=1 && std::abs(py-(revoLcdY+80))<=1);
            assert(revoPenPoint(l,l.panel.x,l.panel.y,px,py) && px==0 && py==0);
            assert(revoPenPoint(l,l.panel.x+l.panel.w-1,l.panel.y+l.panel.h-1,px,py));
            assert(px==revoDigitiserWidth-1 && py==revoDigitiserHeight-1);
            assert(!revoPenPoint(l,l.panel.x-1,cy,px,py) && !revoPenPoint(l,cx,l.panel.y+l.panel.h,px,py));
            // An icon's centre reaches the guest inside that icon's digitiser rectangle.
            const auto& find=uk.keys[revoKeyIndex(RevoLegends::uk,"icon-zoom-in")];
            const auto fr=revoKeyRect(l,find);
            assert(revoPenPoint(l,fr.x+fr.w/2,fr.y+fr.h/2,px,py));
            const SDL_Point pen{px,py};
            assert(SDL_PointInRect(&pen,&find.bounds));
        }
    }

    // Holding a key or icon changes the picture near it only; the charge light the same.
    const auto l=revoLayout(1400,1104,true);
    Image released(1400,1104);
    draw(released,l,RevoVariant::revo,RevoKeysHeld{},false);
    for(size_t i=0;i<uk.count;++i) {
        RevoKeysHeld one;assert(one.Set(uk.keys[i].name,true) && one.Count()==1);
        Image pressed(1400,1104);
        draw(pressed,l,RevoVariant::revo,one,false);
        const auto r=revoKeyRect(l,uk.keys[i]);
        // Icon names are printed in the strip under the panel.
        const int margin=uk.keys[i].part==RevoPart::silkscreen ? r.h/2+40 : 12;
        const auto [changed,stray]=diff(released,pressed,r,revoKeyLowerRect(l,uk.keys[i]),margin);
        if(stray || changed<8) {
            std::fprintf(stderr,"%s: %d changed, %d stray\n",uk.keys[i].name,changed,stray);
            return 1;
        }
    }
    {
        Image lit(1400,1104);
        draw(lit,l,RevoVariant::revo,RevoKeysHeld{},true);
        const auto light=revoScaledRect(l,RevoPart::keyboard,revoChargeLight);
        const auto [changed,stray]=diff(released,lit,light,{0,0,0,0},int(l.keyboard.w*10/revoBodyWidth)+2);
        if(stray || changed<8) {std::fprintf(stderr,"charge light: %d changed, %d stray\n",changed,stray);return 1;}
    }
    // The variants differ only in the body, the badge and the legends.
    for(auto v : {RevoVariant::revoPlus,RevoVariant::mako,RevoVariant::psion618c}) {
        Image other(1400,1104);
        draw(other,l,v,RevoKeysHeld{},false);
        int changed=0;
        for(int y=0;y<1104;++y)for(int x=0;x<1400;++x)changed+=std::memcmp(released.pixel(x,y),other.pixel(x,y),3)!=0;
        assert(changed>0);
    }
    // The 618c prints its icon names in Traditional Chinese from the shared glyph set, using every
    // glyph of the set; the other Revos print their legends.
    {
        struct Name { const char* icon; const char* name; };
        const Name chinese[]={{"icon-system","\xe7\xb3\xbb\xe7\xb5\xb1"},{"icon-contacts","\xe9\x80\xa3\xe7\xb5\xa1\xe4\xba\xba"},
            {"icon-agenda","\xe6\x97\xa5\xe7\xa8\x8b"},{"icon-email","\xe9\x9b\xbb\xe5\xad\x90\xe9\x83\xb5\xe4\xbb\xb6"},
            {"icon-phone","\xe9\x9b\xbb\xe8\xa9\xb1"},{"icon-time","\xe6\x99\x82\xe9\x96\x93"},
            {"icon-calc","\xe8\xa8\x88\xe7\xae\x97\xe5\x99\xa8"},{"icon-jotter","\xe7\xad\x86\xe8\xa8\x98\xe6\x9c\xac"},
            {"icon-extras","\xe5\x85\xb6\xe5\xae\x83\xe5\x8a\x9f\xe8\x83\xbd"}};
        std::set<uint32_t> glyphs,used;
        for(const auto& g : cjkGlyphsTraditionalChinese)
            assert(glyphs.insert(g.code).second && g.advance>0 && std::strlen(g.rows)==size_t(cjkGlyphGrid*cjkGlyphGrid/4));
        int named=0;
        for(size_t i=0;i<us.count;++i) {
            const auto& k=us.keys[i];
            for(auto v : {RevoVariant::revo,RevoVariant::revoPlus,RevoVariant::mako})
                assert(revoIconName(v,k)==k.legend && revoIconName(v,uk.keys[i])==uk.keys[i].legend);
            const char* name=revoIconName(RevoVariant::psion618c,k);
            if(k.part!=RevoPart::silkscreen) {assert(name==k.legend);continue;}
            const char* want="";
            for(const auto& c : chinese) if(std::strcmp(c.icon,k.name)==0) want=c.name;
            assert(std::strcmp(name,want)==0 && (*want!=0)==(k.bounds.y>=revoLcdY+160));
            named+=*want!=0;
            for(const char* p=name;*p;) {
                const auto b=static_cast<unsigned char>(*p++);
                assert(b>=0xe0 && b<0xf0);
                uint32_t c=b&0x0f;
                for(int m=0;m<2;++m)c=(c<<6)|(static_cast<unsigned char>(*p++)&0x3f);
                assert(glyphs.count(c));
                used.insert(c);
            }
        }
        assert(named==9 && used==glyphs);

        // Beside the Revo, the 618c's lid differs only in the strip of names under the panel.
        Image chineseLid(1400,1104);
        draw(chineseLid,l,RevoVariant::psion618c,RevoKeysHeld{},false);
        const auto strip=revoScaledRect(l,RevoPart::silkscreen,{0,revoDigitiserHeight,revoDigitiserWidth,16});
        // The keyboards differ too (UK and US legends), so only the lid is counted outside the strip.
        const int changed=diff(released,chineseLid,strip,{0,0,0,0},0).first;
        int outside=0;
        for(int y=l.lid.y;y<l.lid.y+l.lid.h;++y)for(int x=0;x<1400;++x) {
            const SDL_Point p{x,y};
            outside+=!SDL_PointInRect(&p,&strip) && std::memcmp(released.pixel(x,y),chineseLid.pixel(x,y),3)!=0;
        }
        if(outside || changed<400) {std::fprintf(stderr,"618c names: %d changed, %d outside the strip\n",changed,outside);return 1;}
        // A held 618c icon changes the picture near it only.
        for(size_t i=0;i<us.count;++i) {
            if(us.keys[i].part!=RevoPart::silkscreen)continue;
            RevoKeysHeld one;assert(one.Set(us.keys[i].name,true));
            Image pressed(1400,1104);
            draw(pressed,l,RevoVariant::psion618c,one,false);
            const auto r=revoKeyRect(l,us.keys[i]);
            const auto [c,st]=diff(chineseLid,pressed,r,{0,0,0,0},r.h/2+40);
            if(st || c<8) {std::fprintf(stderr,"618c %s: %d changed, %d stray\n",us.keys[i].name,c,st);return 1;}
        }
    }
    std::printf("revo art: %zu keys and icons, matrix, geometry, layouts, pen points, held keys, charge light and 618c names pass\n",uk.count);
    if(const int failed=fiveMxChecks(out))return failed;
    if(out.empty())return 0;

    // Previews: each variant whole, the Revo charging, keys and icons held, and the keyboard
    // alone at 3x its units.
    RevoKeysHeld chord;
    for(const char* name : {"lshift","q","enter","fn","up","icon-agenda","icon-zoom-in"})chord.Set(name,true);
    struct Preview { const char* name; RevoVariant variant; bool charge; bool held; };
    for(const auto& p : {Preview{"revo",RevoVariant::revo,false,false},Preview{"revo-plus",RevoVariant::revoPlus,false,false},
                         Preview{"mako",RevoVariant::mako,false,false},Preview{"psion-618c",RevoVariant::psion618c,false,false},
                         Preview{"revo-charging",RevoVariant::revo,true,false},Preview{"revo-held",RevoVariant::revo,false,true}}) {
        const int w=1653,h=w*(revoLidHeight+revoKeyboardHeight)/revoBodyWidth;
        Image image(w,h);
        draw(image,revoLayout(w,h,true),p.variant,p.held ? chord : RevoKeysHeld{},p.charge);
        image.save(out+"/"+p.name+".png");
    }
    {
        const int w=3*revoBodyWidth,h=3*revoKeyboardHeight;
        Image image(w,h);
        RevoLayout k{{0,0,w,h},{0,0,0,0},{0,0,0,0},{0,0,0,0},{0,0,w,h},RevoVariant::revo};
        drawRevoControls(image.renderer,k,RevoVariant::revo,RevoKeysHeld{},false);
        image.save(out+"/keyboard-3x-uk.png");
        Image us3(w,h);
        drawRevoControls(us3.renderer,k,RevoVariant::mako,RevoKeysHeld{},AttentionState::red);
        us3.save(out+"/keyboard-3x-us-charging.png");
    }
    {
        const int w=1920,h=1080;
        Image image(w,h);
        draw(image,revoLayout(w,h,false),RevoVariant::revo,RevoKeysHeld{},false);
        image.save(out+"/revo-lid-only.png");
    }
    // At device scales: the 618c at 1x, 2x and 3x and held at 2x, the Revo at 1x.
    struct Scaled { const char* name; RevoVariant variant; float scale; bool held; };
    for(const auto& p : {Scaled{"psion-618c-1x",RevoVariant::psion618c,1,false},Scaled{"psion-618c-2x",RevoVariant::psion618c,2,false},
                         Scaled{"psion-618c-3x",RevoVariant::psion618c,3,false},Scaled{"psion-618c-held-2x",RevoVariant::psion618c,2,true},
                         Scaled{"revo-1x",RevoVariant::revo,1,false}}) {
        const auto l=revoDeviceLayout(true,p.scale,p.variant);
        Image image(l.body.w,l.body.h);
        draw(image,l,p.variant,p.held ? chord : RevoKeysHeld{},false);
        image.save(out+"/"+p.name+".png");
    }
    std::printf("previews written to %s\n",out.c_str());
    return 0;
}
