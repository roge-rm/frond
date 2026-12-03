// Art for Palm devices that aren't emulated yet: key geometry, hit testing, the hidden keyboard,
// held keys and a few colours of each bar and silkscreen. With an output folder it also writes
// preview PNGs: each device whole at 1x and 3x and with a key held.
#include "DeviceControls.h"
#include "Treo650WindowFit.h"
#include <SDL_image.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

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
    SDL_Color at(int x, int y) const {
        const Uint8* p=static_cast<const Uint8*>(surface->pixels)+y*surface->pitch+x*4;
        return {p[0],p[1],p[2],255};
    }
    void save(const std::string& path) {
        SDL_RenderPresent(renderer);
        if(IMG_SavePNG(surface,path.c_str())!=0) {std::fprintf(stderr,"%s: %s\n",path.c_str(),IMG_GetError());std::exit(1);}
    }
};
int brightness(SDL_Color c) {return c.r+c.g+c.b;}

// One device's LCD size and art.
struct Device {
    const char* name;
    DeviceArt art;
    int lcdWidth, lcdHeight;
};

// Silkscreen rows in window pixels at scale 1, 0 for none.
int silkRows(const Device& d) {
    const auto& silk=deviceSilkscreen(d.art);
    return silk.count ? silk.height/silk.unit : 0;
}

// Draws the device at scale with the given keys held: a blank grey-green LCD with a grid, so it
// isn't taken for a running guest, the silkscreen under it and the strip under that.
void drawDevice(Image& image, const Device& d, float scale, DeviceKeyMask pressed, const DeviceControlView& view={}) {
    const int screenHeight=d.lcdHeight+silkRows(d);
    const SDL_Rect lcd{0,0,int(d.lcdWidth*scale),int(d.lcdHeight*scale)};
    image.fill(lcd,178,186,170);
    for(int i=1;i<8;++i) {
        image.fill({lcd.w*i/8,0,1,lcd.h},160,168,152);
        image.fill({0,lcd.h*i/8,lcd.w,1},160,168,152);
    }
    const auto& silk=deviceSilkscreen(d.art);
    if(silk.count) {
        auto* texture=createDeviceSilkscreen(image.renderer,silk,scale);
        assert(texture);
        const SDL_Rect dest{0,lcd.h,lcd.w,int(std::lround(silkRows(d)*scale))};
        SDL_RenderCopy(image.renderer,texture,nullptr,&dest);
        SDL_DestroyTexture(texture);
    }
    drawDeviceControls(image.renderer,deviceControls(d.art),d.lcdWidth,screenHeight,scale,pressed,view,{});
}

int imageHeight(const Device& d, float scale, const DeviceControlView& view={}) {
    const auto& p=deviceControls(d.art);
    return int(std::lround((d.lcdHeight+silkRows(d)+deviceControlsHeight(p,d.lcdWidth,view))*scale));
}

// Strip-unit rectangle of a key in window pixels at scale 1.
SDL_Rect windowRect(const Device& d, const DeviceButton& b) {
    return deviceButtonRect(deviceControls(d.art),b,d.lcdWidth,d.lcdHeight+silkRows(d));
}

// The key at a window pixel at scale 1.
KeyId keyAt(const Device& d, int x, int y, const DeviceControlView& view={}) {
    return deviceControlAt(deviceControls(d.art),d.lcdWidth,d.lcdHeight+silkRows(d),x,y,view);
}

// Every key hits at its centre and the profile's keys are unique, inside the strip and apart.
void checkKeys(const Device& d) {
    const auto& p=deviceControls(d.art);
    std::set<int> keys;
    for(size_t i=0;i<p.count;++i) {
        const auto& b=p.buttons[i];
        assert(keys.insert(b.key).second);
        assert(b.bounds.x>=0 && b.bounds.y>=0 && b.bounds.x+b.bounds.w<=p.width && b.bounds.y+b.bounds.h<=p.height);
        if(b.section==DeviceControlSection::keyboard)assert(b.bounds.y>=p.height-p.keyboardHeight);
        else assert(b.bounds.y+b.bounds.h<=p.height-p.keyboardHeight);
        const auto r=windowRect(d,b);
        assert(keyAt(d,r.x+r.w/2,r.y+r.h/2)==b.key);
        if(deviceNavigatorButton(p,b))continue;
        for(size_t j=i+1;j<p.count;++j) {
            const auto& o=p.buttons[j];
            if(deviceNavigatorButton(p,o))continue;
            SDL_Rect overlap;
            assert(!SDL_IntersectRect(&b.bounds,&o.bounds,&overlap));
        }
    }
}

// A held key changes pixels on itself and nowhere far from it.
void checkHeld(const Device& d, KeyId key, float scale) {
    const auto& p=deviceControls(d.art);
    const int w=int(d.lcdWidth*scale),h=imageHeight(d,scale);
    Image a(w,h),b(w,h);
    drawDevice(a,d,scale,0);
    drawDevice(b,d,scale,deviceKeyBit(key));
    SDL_Rect r{0,0,0,0};
    for(size_t i=0;i<p.count;++i) {
        const auto& button=p.buttons[i];
        if(button.key!=key)continue;
        // A five-way part shades across the ring's diagonals, so take the whole ring.
        r=windowRect(d,deviceNavigatorButton(p,button) ? DeviceButton{key,p.navigator,"",button.icon} : button);
    }
    assert(r.w>0);
    const int m=int(6*scale);
    int changed=0,stray=0;
    for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
        const auto pa=a.at(x,y),pb=b.at(x,y);
        if(pa.r==pb.r && pa.g==pb.g && pa.b==pb.b)continue;
        if(x>=(r.x-1)*scale-m && x<(r.x+r.w+1)*scale+m && y>=(r.y-1)*scale-m && y<(r.y+r.h+1)*scale+m)++changed;
        else ++stray;
    }
    assert(changed>20 && stray==0);
}

// Each device whole at 1x, 2x and 3x, and with a key held at 3x.
void renders(const Device& d, const std::string& out, KeyId held) {
    if(out.empty())return;
    for(float scale:{1.f,2.f,3.f}) {
        Image image(int(d.lcdWidth*scale),imageHeight(d,scale));
        drawDevice(image,d,scale,0);
        image.save(out+"/"+d.name+"-"+std::to_string(int(scale))+"x.png");
    }
    Image image(int(d.lcdWidth*3),imageHeight(d,3));
    drawDevice(image,d,3,deviceKeyBit(held));
    image.save(out+"/"+d.name+"-held-3x.png");
}

void treo650(const std::string& out) {
    const Device d{"treo-650",DeviceArt::treo650,320,320};
    const auto& p=deviceControls(d.art);
    assert(p.width==320 && p.height==252 && p.unit==1 && p.keyboardHeight==155);
    // The desktop fits its window to the profile's strip height, so it matches the art.
    const auto* profile=deviceProfileNamed5("palm-treo650");
    assert(profile && profile->art==DeviceArt::treo650 && profile->frontend.stripHeight==p.height &&
           profile->frontend.silkscreenHeight==0);
    assert(p.style==DeviceControlStyle::treo650 && !deviceSilkscreen(d.art).count);
    // Six bar keys, the five-way's five parts and 35 keyboard keys, then Menu in the keyboard range.
    assert(p.count==46);
    int keyboard=0;
    for(size_t i=0;i<p.count;++i)if(p.buttons[i].section==DeviceControlSection::keyboard) {
        assert(p.buttons[i].key==treoKey(keyboard));
        ++keyboard;
    }
    assert(keyboard==35 && treoKey(35)<keyIdVoice);
    checkKeys(d);
    // The five-way's middle, its ring and the gaps round the bar keys.
    const int top=d.lcdHeight;
    assert(keyAt(d,160,top+65)==keyIdSelect && keyAt(d,160,top+40)==keyIdUp && keyAt(d,116,top+65)==keyIdLeft);
    assert(keyAt(d,50,top+24)==keyInvalid && keyAt(d,100,top+90)==keyInvalid && keyAt(d,160,top+4)==keyInvalid);
    // The five-way is an egg, broad end up: it reaches the rectangle's sides near its middle, its
    // upper corners come in less than its lower ones, and it hits only inside its outline.
    assert(p.navigatorEgg>0 && keyAt(d,112,top+64)==keyIdLeft && keyAt(d,208,top+64)==keyIdRight);
    assert(keyAt(d,120,top+48)==keyIdLeft && keyAt(d,120,top+88)==keyInvalid);
    assert(keyAt(d,200,top+48)==keyIdRight && keyAt(d,200,top+88)==keyInvalid);
    assert(keyAt(d,160,top+36)==keyIdUp && keyAt(d,160,top+94)==keyIdDown);
    for(float x=110;x<=210;x+=0.5f)for(float y=35;y<=95;y+=0.5f) {
        const float egg=deviceEggDistance(p.navigator,p.navigatorEgg,x,y);
        assert((egg<=0)==(deviceNavigatorAt(p,x,y)!=keyInvalid));
    }
    // The keyboard rows curve up towards the ends: Q and P sit 19 units above T and Y.
    const auto rowTop=[&](KeyId key) {for(size_t i=0;i<p.count;++i)if(p.buttons[i].key==key)return p.buttons[i].bounds.y;return -1;};
    assert(rowTop(treoKey(0))==rowTop(treoKey(9)) && rowTop(treoKey(4))-rowTop(treoKey(0))==19);
    // Between keyboard keys, across a row and between rows.
    assert(keyAt(d,38,top+115)==keyInvalid && keyAt(d,48,top+137)==keyInvalid);
    // Hidden, the keyboard's rows go and its keys don't hit.
    DeviceControlView hidden;hidden.keyboard=false;
    assert(deviceControlsHeight(p,320)==252 && deviceControlsHeight(p,320,hidden)==97);
    assert(keyAt(d,17,top+124,hidden)==keyInvalid && keyAt(d,17,top+124)==treoKey(0));
    // The desktop's fit sizes (Treo650WindowFit.h) match the art.
    assert(treo650WindowFit(true).width==320 && treo650WindowFit(true).height==320+deviceControlsHeight(p,320));
    assert(treo650WindowFit(false).width==320 && treo650WindowFit(false).height==320+deviceControlsHeight(p,320,hidden));
    {
        Image image(320,imageHeight(d,1,hidden));
        drawDevice(image,d,1,0,hidden);
        assert(image.surface->h==417);
    }
    renders(d,out,treoKey(13));

    // Colours: the green Phone and red End icons, a pearl letter key, a navy number key, the
    // chrome band and the grey body.
    Image image(640,imageHeight(d,2));
    drawDevice(image,d,2,0);
    auto pixel=[&](float x,float y) {return image.at(int(x*2),int((top+y)*2));};
    auto count=[&](SDL_Rect r,auto test) {
        int n=0;
        for(int y=r.y*2;y<(r.y+r.h)*2;++y)for(int x=r.x*2;x<(r.x+r.w)*2;++x)if(test(image.at(x,top*2+y)))++n;
        return n;
    };
    assert(count({13,48,28,32},[](SDL_Color c) {return c.g>c.r+50 && c.g>c.b+40;})>20);
    assert(count({279,48,28,32},[](SDL_Color c) {return c.r>c.g+80 && c.r>c.b+80;})>20);
    const auto q=pixel(14,110),e=pixel(76,126);
    assert(brightness(q)>600 && brightness(e)<300 && e.b>e.r+15);
    assert(brightness(pixel(8,30))>480 && brightness(pixel(300,100))>200);
    // Legends: dark ink on the pearl Q, light on the navy E.
    assert(count({14,114,12,18},[](SDL_Color c) {return brightness(c)<200;})>10);
    assert(count({74,118,12,18},[](SDL_Color c) {return brightness(c)>600;})>10);

    for(KeyId key:{keyIdHard1,keyIdPower,keyIdHome,treoKey(35),keyIdSelect,treoKey(0),treoKey(2),treoKey(32)})
        checkHeld(d,key,1);

    // The Sprint finish: the same keys and hits, near-black rails, a slate blue deck, pale letter
    // keys and teal-blue number keys.
    const Device sprint{"treo-650-sprint",DeviceArt::treo650Sprint,320,320};
    const auto& sp=deviceControls(sprint.art);
    assert(sp.style==DeviceControlStyle::treo650Sprint && sp.count==p.count && sp.buttons==p.buttons);
    assert(sp.height==p.height && sp.keyboardHeight==p.keyboardHeight && sp.navigatorEgg==p.navigatorEgg);
    assert(keyAt(sprint,160,top+65)==keyIdSelect && keyAt(sprint,17,top+124)==treoKey(0));
    renders(sprint,out,treoKey(13));
    Image si(640,imageHeight(sprint,2));
    drawDevice(si,sprint,2,0);
    auto spx=[&](float x,float y) {return si.at(int(x*2),int((top+y)*2));};
    const auto rail=spx(2,180),deck=spx(160,140),sq=spx(14,110),se=spx(76,126);
    assert(brightness(rail)<130 && deck.b>deck.r+20 && brightness(deck)<480);
    assert(brightness(sq)>520 && se.b>se.r+40 && se.g>se.r+20 && brightness(se)<420);
    // Every key sits on the deck clear of the rails: deck colour between the rail and the outer keys.
    for(size_t i=0;i<sp.count;++i)if(sp.buttons[i].section==DeviceControlSection::keyboard)
        assert(sp.buttons[i].bounds.x>=8 && sp.buttons[i].bounds.x+sp.buttons[i].bounds.w<=312);
    for(auto edge:{spx(7,180),spx(313,180),spx(7,112),spx(313,112)})assert(edge.b>edge.r+20 && brightness(edge)>=130);
    for(KeyId key:{keyIdPower,keyIdSelect,treoKey(2),treoKey(32)})checkHeld(sprint,key,1);
}

void zire31(const std::string& out) {
    const Device d{"zire-31",DeviceArt::zire31,160,160};
    const auto& p=deviceControls(d.art);
    const auto& silk=deviceSilkscreen(d.art);
    assert(p.width==320 && p.height==146 && p.unit==2 && p.count==8 && p.style==DeviceControlStyle::zire31);
    assert(silk.count==8 && silk.unit==2 && silk.height==128 && silkRows(d)==64 && silk.style==SilkscreenStyle::zire31);
    for(size_t i=0;i<silk.count;++i) {
        const auto& r=silk.buttons[i].bounds;
        assert(r.x>=0 && r.y>=0 && r.x+r.w<=silk.width && r.y<silk.height);
    }
    checkKeys(d);
    // Window pixels: the strip starts under the 160 LCD rows and the 64 silkscreen rows.
    const int top=224;
    assert(deviceControlsHeight(p,160)==73);
    assert(keyAt(d,80,top+33)==keyIdSelect && keyAt(d,80,top+15)==keyIdUp && keyAt(d,62,top+33)==keyIdLeft);
    assert(keyAt(d,37,top+33)==keyIdHard1 && keyAt(d,122,top+33)==keyIdHard2 && keyAt(d,8,top+33)==keyIdPower);
    assert(keyAt(d,52,top+33)==keyInvalid && keyAt(d,110,top+50)==keyInvalid && keyAt(d,27,top+50)==keyInvalid);
    // Measured: the power key outside the panel on the left, the keys level with the five-way's
    // middle, and a chin under the panel.
    const auto& nav=p.navigator;
    assert(p.buttons[0].bounds.x+p.buttons[0].bounds.w<37 && p.height-(nav.y+nav.h)>=36);
    for(int k=1;k<3;++k)assert(std::abs(p.buttons[k].bounds.y*2+p.buttons[k].bounds.h-(nav.y*2+nav.h))<=2);

    // Colours at 2x: the black silkscreen and its light discs, the blue body, blue app keys,
    // the black five-way and the green power light.
    Image image(320,imageHeight(d,2));
    drawDevice(image,d,2,0);
    auto pixel=[&](float x,float y) {return image.at(int(x*2),int(y*2));};
    assert(brightness(pixel(80,163))<150 && brightness(pixel(12,176))>450 && brightness(pixel(149,176))>450);
    const auto blue=pixel(5,top+6);
    assert(blue.b>blue.r+30);
    const auto app=pixel(30,top+33);
    assert(brightness(app)<420 && app.b>app.r+30);
    // The key face is clearly darker than the raised panel face beside it.
    assert(brightness(pixel(12,top+33))>brightness(app)+40);
    assert(brightness(pixel(64,top+33))<200);
    int green=0;
    for(int y=(top+29)*2;y<(top+37)*2;++y)for(int x=0;x<20;++x) {
        const auto c=image.at(x,y);
        if(c.g>c.r+60 && c.g>c.b+40)++green;
    }
    assert(green>4);

    // A held app key is clearly darker over its face, not only round its edge.
    {
        Image held(320,imageHeight(d,2));
        drawDevice(held,d,2,deviceKeyBit(keyIdHard1));
        long idle=0,sunk=0;
        const auto r=windowRect(d,p.buttons[1]);
        assert(p.buttons[1].key==keyIdHard1);
        for(int y=(r.y+4)*2;y<(r.y+r.h-4)*2;++y)for(int x=(r.x+4)*2;x<(r.x+r.w-4)*2;++x) {
            idle+=brightness(image.at(x,y));
            sunk+=brightness(held.at(x,y));
        }
        assert(sunk*10<idle*7);
    }
    for(KeyId key:{keyIdPower,keyIdHard1,keyIdHard2,keyIdSelect,keyIdUp,keyIdRight})checkHeld(d,key,2);
    renders(d,out,keyIdHard1);
}

void palmZ22(const std::string& out) {
    const Device d{"palm-z22",DeviceArt::palmZ22,160,160};
    const auto& p=deviceControls(d.art);
    const auto& silk=deviceSilkscreen(d.art);
    assert(p.style==DeviceControlStyle::palmZ22 && p.count==8 && deviceControlsHeight(p,d.lcdWidth)==69);
    assert(silk.style==SilkscreenStyle::palmZ22 && silk.count==8 && silk.unit==2 && silkRows(d)==68);
    for(size_t i=0;i<silk.count;++i) {
        const auto& r=silk.buttons[i].bounds;
        assert(r.x>=0 && r.y>=0 && r.x+r.w<=silk.width && r.y+r.h<=silk.height);
    }
    assert(silk.letters.y+silk.letters.h==134 && silk.numbers.y+silk.numbers.h==134);
    checkKeys(d);
    const int top=d.lcdHeight+silkRows(d);
    assert(keyAt(d,80,top-1)==keyInvalid && keyAt(d,80,top+62)==keyInvalid);
    // Measured: Calendar and Contacts are the two ends of one capsule either side of the five-way,
    // level with its middle, over a chin.
    const auto& nav=p.navigator;const auto& cal=p.buttons[1].bounds;const auto& con=p.buttons[2].bounds;
    assert(p.buttons[1].key==keyIdHard1 && p.buttons[2].key==keyIdHard2);
    assert(cal.x+cal.w<=nav.x && con.x>=nav.x+nav.w && cal.y==con.y && cal.h==con.h && cal.x+con.x+con.w==320);
    assert(std::abs(cal.y*2+cal.h-(nav.y*2+nav.h))<=2 && p.height-(nav.y+nav.h)>=16);
    assert(keyAt(d,30,top+33)==keyIdHard1 && keyAt(d,130,top+33)==keyIdHard2 && keyAt(d,5,top+7)==keyIdPower);

    Image image(320,imageHeight(d,2));
    drawDevice(image,d,2,0);
    assert(brightness(image.at(160,160*2+18))<120 && brightness(image.at(72,top*2+7))>600);
    // The Home glyph is printed directly on the dark silkscreen.
    int ink=0;
    for(int y=160*2+14;y<160*2+46;++y)for(int x=8;x<40;++x)
        if(brightness(image.at(x,y))>400)++ink;
    assert(ink>30 && ink<360);
    for(size_t i=0;i<p.count;++i)checkHeld(d,p.buttons[i].key,2);
    renders(d,out,keyIdSelect);
}

void pilot(const std::string& out) {
    const Device d{"pilot-professional",DeviceArt::pilotProfessional,160,160};
    const auto& p=deviceControls(d.art);
    const auto& silk=deviceSilkscreen(d.art);
    assert(p.width==320 && p.height==108 && p.unit==2 && p.count==7 && p.style==DeviceControlStyle::pilot);
    assert(silk.count==6 && silk.unit==2 && silk.height==120 && silkRows(d)==60 && silk.style==SilkscreenStyle::pilot);
    checkKeys(d);
    // Window pixels: the strip starts under the 160 LCD rows and the 60 silkscreen rows.
    const int top=220;
    assert(deviceControlsHeight(p,160)==54);
    assert(keyAt(d,20,top+17)==keyIdHard1 && keyAt(d,50,top+17)==keyIdHard2 && keyAt(d,110,top+17)==keyIdHard3);
    assert(keyAt(d,140,top+17)==keyIdHard4 && keyAt(d,80,top+10)==keyIdUp && keyAt(d,80,top+23)==keyIdDown);
    assert(keyAt(d,3,top+16)==keyIdPower);
    // Between the scroll bars, round the round keys' corners and in the chin under the row.
    assert(keyAt(d,80,top+17)==keyInvalid && keyAt(d,6,top+6)==keyInvalid && keyAt(d,80,top+46)==keyInvalid);

    // Colours at 2x: pale print with dark discs and light glyphs, the charcoal body, dark round
    // keys with light icons and the teal power key.
    Image image(320,imageHeight(d,2));
    drawDevice(image,d,2,0);
    auto pixel=[&](float x,float y) {return image.at(int(x*2),int(y*2));};
    assert(brightness(pixel(80,165))>450 && brightness(pixel(13,182))<250 && brightness(pixel(150,211))<250);
    const auto body=pixel(80,top+4);
    assert(brightness(body)>100 && brightness(body)<260);
    assert(brightness(pixel(13,top+20.5f))<250);
    // The chin under the keys runs down to the darker base's lip.
    assert(p.height-(p.buttons[0].bounds.y+p.buttons[0].bounds.h)>=40);
    int teal=0,light=0;
    for(int y=(top+8)*2;y<(top+25)*2;++y)for(int x=0;x<14;++x) {
        const auto c=image.at(x,y);
        if(c.g>c.r+60 && c.b>c.r+50)++teal;
    }
    for(int y=(top+10)*2;y<(top+24)*2;++y)for(int x=28;x<52;++x)if(brightness(image.at(x,y))>500)++light;
    assert(teal>20 && light>10);

    for(KeyId key:{keyIdHard1,keyIdHard2,keyIdHard3,keyIdHard4,keyIdUp,keyIdDown,keyIdPower})checkHeld(d,key,2);
    renders(d,out,keyIdUp);
}

void pilotSiblings(const std::string& out) {
    const Device professional{"pilot-professional",DeviceArt::pilotProfessional,160,160};
    const Device personal{"pilot-personal",DeviceArt::pilotPersonal,160,160};
    const Device early[]={{"pilot-1000",DeviceArt::pilot1000,160,160},{"pilot-5000",DeviceArt::pilot5000,160,160}};
    const auto& personalControls=deviceControls(personal.art);
    assert(personalControls.style==DeviceControlStyle::pilotPersonal);
    assert(personalControls.buttons==deviceControls(professional.art).buttons);
    checkKeys(personal);
    checkHeld(personal,keyIdHard1,2);
    Image professionalImage(320,imageHeight(professional,2));
    Image personalImage(320,imageHeight(personal,2));
    drawDevice(professionalImage,professional,2,0);
    drawDevice(personalImage,personal,2,0);
    const auto proColour=professionalImage.at(130,470);
    const auto personalColour=personalImage.at(130,470);
    assert(personalColour.r>proColour.r && personalColour.b>proColour.b);
    renders(personal,out,keyIdUp);

    for(const auto& d:early) {
        const auto& profile=deviceControls(d.art);
        const auto& silk=deviceSilkscreen(d.art);
        assert(profile.style==DeviceControlStyle::pilotEarly && profile.count==7 && deviceControlsHeight(profile,160)==54);
        assert(silk.style==SilkscreenStyle::pilotEarly && silk.count==4 && silkRows(d)==60);
        checkKeys(d);
        assert(keyAt(d,80,237)==keyInvalid);
        for(KeyId key:{keyIdHard1,keyIdHard4,keyIdUp,keyIdDown,keyIdPower})checkHeld(d,key,2);
        renders(d,out,keyIdUp);
    }
}
}  // namespace

int main(int argc, char** argv) {
    const std::string out=argc>1 ? argv[1] : "";
    treo650(out);
    zire31(out);
    palmZ22(out);
    pilot(out);
    pilotSiblings(out);
    std::puts("palm candidate art ok");
    return 0;
}
