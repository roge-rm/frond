// Art for Windows CE devices: the HP 360LX's key geometry, hit testing, hidden keyboard, held keys
// and colours, and the Device Emulator's bars. With an output folder it also writes preview PNGs of the
// 360LX and the iPAQs (each whole at 1x, 2x and 3x, with a key held, and with the keyboard hidden and
// the bar left out) and of every Device Emulator bar at each screen size.
#include "DeviceControls.h"
#include <SDL_image.h>
#include <cassert>
#include <cstdio>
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

struct Device {
    const char* name;
    DeviceArt art;
    int lcdWidth, lcdHeight;
};

// A blank grey-green LCD with a grid, so it isn't taken for a running guest, and the strip under it.
void drawDevice(Image& image, const Device& d, float scale, DeviceKeyMask pressed, const DeviceControlView& view={}) {
    const SDL_Rect lcd{0,0,int(d.lcdWidth*scale),int(d.lcdHeight*scale)};
    image.fill(lcd,178,186,170);
    for(int i=1;i<8;++i) {
        image.fill({lcd.w*i/8,0,1,lcd.h},160,168,152);
        image.fill({0,lcd.h*i/8,lcd.w,1},160,168,152);
    }
    drawDeviceControls(image.renderer,deviceControls(d.art),d.lcdWidth,d.lcdHeight,scale,pressed,view,{});
}
int imageHeight(const Device& d, float scale, const DeviceControlView& view={}) {
    return int(std::lround((d.lcdHeight+deviceControlsHeight(deviceControls(d.art),d.lcdWidth,view))*scale));
}
SDL_Rect windowRect(const Device& d, const DeviceButton& b) {
    return deviceButtonRect(deviceControls(d.art),b,d.lcdWidth,d.lcdHeight);
}
KeyId keyAt(const Device& d, int x, int y, const DeviceControlView& view={}) {
    return deviceControlAt(deviceControls(d.art),d.lcdWidth,d.lcdHeight,x,y,view);
}

// A held key changes pixels on itself and nowhere far from it.
void checkHeld(const Device& d, const DeviceButton& button, float scale) {
    const int w=int(d.lcdWidth*scale),h=imageHeight(d,scale);
    Image a(w,h),b(w,h);
    drawDevice(a,d,scale,0);
    drawDevice(b,d,scale,deviceKeyBit(button.key));
    const SDL_Rect r=windowRect(d,button);
    const int m=int(3*scale);
    int changed=0,stray=0;
    for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
        const auto pa=a.at(x,y),pb=b.at(x,y);
        if(pa.r==pb.r && pa.g==pb.g && pa.b==pb.b)continue;
        if(x>=r.x*scale-m && x<(r.x+r.w)*scale+m && y>=r.y*scale-m && y<(r.y+r.h)*scale+m)++changed;
        else ++stray;
    }
    if(changed<=20 || stray)std::fprintf(stderr,"%s key %d: changed %d stray %d\n",d.name,button.key,changed,stray);
    assert(changed>20 && stray==0);
}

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
    // Hidden: the keyboard where there is one, and the whole bar.
    DeviceControlView hidden;hidden.keyboard=false;
    DeviceControlView bare;bare.bare=true;
    for(float scale:{1.f,2.f}) {
        const std::string suffix="-"+std::to_string(int(scale))+"x.png";
        if(deviceControls(d.art).keyboardHeight) {
            Image image(int(d.lcdWidth*scale),std::max(1,imageHeight(d,scale,hidden)));
            drawDevice(image,d,scale,0,hidden);
            image.save(out+"/"+d.name+"-no-keyboard"+suffix);
        }
        Image image(int(d.lcdWidth*scale),imageHeight(d,scale,bare));
        drawDevice(image,d,scale,0,bare);
        image.save(out+"/"+d.name+"-bare"+suffix);
    }
}

void hp360lx(const std::string& out) {
    const Device d{"hp-360lx",DeviceArt::hp360lx,640,240};
    assert(deviceArt("hp-360lx")==d.art && !deviceSilkscreen(d.art).count);
    const auto& p=deviceControls(d.art);
    assert(p.width==640 && p.height==266 && p.unit==1 && p.keyboardHeight==266 && p.style==DeviceControlStyle::hp360lx);
    assert(p.count==size_t(hp360lxKeyCount) && p.navigator.w==0);
    // Every key is a keyboard key in id order, inside the strip, apart from the others, and hits
    // at its middle and just inside each side.
    std::set<int> keys;
    const int top=d.lcdHeight,kbTop=p.height-p.keyboardHeight;
    for(size_t i=0;i<p.count;++i) {
        const auto& b=p.buttons[i];
        assert(b.key==hp360lxKey(int(i)) && b.section==DeviceControlSection::keyboard && keys.insert(b.key).second);
        assert(b.bounds.x>=0 && b.bounds.x+b.bounds.w<=p.width && b.bounds.y>=kbTop && b.bounds.y+b.bounds.h<=p.height);
        const auto r=windowRect(d,b);
        assert(keyAt(d,r.x+r.w/2,r.y+r.h/2)==b.key && keyAt(d,r.x+2,r.y+r.h/2)==b.key && keyAt(d,r.x+r.w-3,r.y+r.h/2)==b.key);
        for(size_t j=i+1;j<p.count;++j) {
            SDL_Rect overlap;
            assert(!SDL_IntersectRect(&b.bounds,&p.buttons[j].bounds,&overlap));
        }
    }
    // Five rows of 14, 14, 13, 13 and 10 keys, each row level and left to right.
    const int rows[]={14,14,13,13,10};
    size_t at=0;
    for(int r=0;r<5;++r) {
        for(int k=0;k<rows[r];++k,++at) {
            assert(p.buttons[at].bounds.y==36+39*r && p.buttons[at].bounds.h==28);
            if(k)assert(p.buttons[at].bounds.x>p.buttons[at-1].bounds.x+p.buttons[at-1].bounds.w);
        }
    }
    assert(at==p.count);
    // Keys are nearly square, as on the real keyboard: 33 by 28 on a 42.5 by 39 pitch.
    assert(p.buttons[1].bounds.w==33 && p.buttons[2].bounds.x-p.buttons[1].bounds.x>=42 &&
           p.buttons[16].bounds.y-p.buttons[2].bounds.y==39);
    // Gaps between keys across a row and between rows, the join and the deck's edge.
    assert(keyAt(d,65,top+50)==keyInvalid && keyAt(d,80,top+69)==keyInvalid && keyAt(d,320,top+8)==keyInvalid);
    assert(keyAt(d,320,top+30)==keyInvalid && keyAt(d,3,top+114)==keyInvalid && keyAt(d,320,top+254)==keyInvalid);
    // The join between the screen and the keys is thin: the well and its first row start close under it.
    assert(p.buttons[0].bounds.y<=40);
    // The space bar is long, Enter and the left Shift wide.
    assert(p.buttons[58].bounds.w>5*p.buttons[1].bounds.w && p.buttons[40].bounds.w>p.buttons[1].bounds.w*3/2);
    assert(p.buttons[41].bounds.w>2*p.buttons[1].bounds.w);
    // Hidden, the whole strip goes with the keyboard, join and lip included, as the device has no
    // soft buttons, and nothing under the screen hits.
    DeviceControlView hidden;hidden.keyboard=false;
    assert(deviceControlsHeight(p,640)==266 && deviceControlsHeight(p,640,hidden)==0 && deviceControlsUnits(p,hidden)==0);
    assert(keyAt(d,44,top+50)==hp360lxKey(0) && keyAt(d,44,top+50,hidden)==keyInvalid);
    for(int y=top;y<top+266;y+=3)for(int x=0;x<640;x+=3)assert(keyAt(d,x,y,hidden)==keyInvalid);

    renders(d,out,hp360lxKey(48));

    // Colours at 2x: the slate hinge barrel under a dark line, a light key with dark ink, a dark modifier,
    // the teal backlight key, a number pad digit light on a dark box, the panel between keys, the
    // blue Alt legend and Contrast print, the orange Num Lock and the model number.
    Image image(1280,imageHeight(d,2));
    drawDevice(image,d,2,0);
    auto pixel=[&](float x,float y) {return image.at(int(x*2),int((top+y)*2));};
    auto count=[&](SDL_Rect r,auto test) {
        int n=0;
        for(int y=r.y*2;y<(r.y+r.h)*2;++y)for(int x=r.x*2;x<(r.x+r.w)*2;++x)if(test(image.at(x,top*2+y)))++n;
        return n;
    };
    const auto barrel=pixel(320,7);
    assert(brightness(barrel)>150 && brightness(barrel)<300 && barrel.b>barrel.r+8);
    assert(brightness(pixel(320,0.5f))<120);
    assert(brightness(pixel(95,44))>540 && brightness(pixel(44,41))<380 && brightness(pixel(44,41))>280);
    const auto panel=pixel(65,50);
    assert(brightness(panel)>150 && brightness(panel)<260);
    const auto teal=pixel(184,214);
    assert(teal.g>teal.r+60 && teal.b>teal.r+40);
    assert(count({73,75,33,28},[](SDL_Color c) {return brightness(c)<200;})>100);
    assert(count({390,79,7,6},[](SDL_Color c) {return brightness(c)<350;})>60);
    assert(count({390,79,7,6},[](SDL_Color c) {return brightness(c)>600;})>10);
    assert(count({390,79,7,6},[](SDL_Color c) {return c.b>c.r+40;})==0);
    assert(count({124,192,45,28},[](SDL_Color c) {return c.b>c.r+60;})>60);
    assert(count({406,140,76,10},[](SDL_Color c) {return c.b>c.r+60;})>60);
    assert(count({28,222,45,8},[](SDL_Color c) {return c.r>c.b+80;})>40);
    assert(count({560,19,52,10},[](SDL_Color c) {return brightness(c)>420;})>60);

    for(size_t i:{0u,1u,13u,28u,40u,41u,48u,53u,57u,58u,63u})checkHeld(d,p.buttons[i],1);
}

// The iPAQs, for renders only; tests/device-controls.cpp checks their geometry.
void ipaqRenders(const std::string& out) {
    renders({"hp-ipaq-210",DeviceArt::hpIpaq210,480,640},out,keyIdHard1);
    renders({"hp-ipaq-h4350",DeviceArt::hpIpaqH4350,240,320},out,h4350Key(0));
    renders({"hp-ipaq-rx1950",DeviceArt::hpIpaqRx1950,240,320},out,keyIdHard1);
}

// The Microsoft Device Emulator's bars, picked by the image's kind and screen and scaled to the
// screen's width: every key, the five-way, gaps, held keys, colours and the hidden keypad, then
// renders of every variant at each screen size the SDK images use.
struct Screen {int w,h;};
const Screen deScreens[]={{240,320},{240,240},{240,400},{320,320},{480,640},{480,480},{480,800},{480,854},
                          {320,240},{400,240},{640,480},{800,480}};
const Screen spScreens[]={{176,220},{240,320},{320,240}};

void drawProfile(Image& image, const DeviceControlProfile& p, int w, int h, float scale, DeviceKeyMask pressed,
                 const DeviceControlView& view={}) {
    const SDL_Rect lcd{0,0,int(w*scale),int(h*scale)};
    image.fill(lcd,178,186,170);
    for(int i=1;i<8;++i) {
        image.fill({lcd.w*i/8,0,1,lcd.h},160,168,152);
        image.fill({0,lcd.h*i/8,lcd.w,1},160,168,152);
    }
    drawDeviceControls(image.renderer,p,w,h,scale,pressed,view,{});
}
int profileHeight(const DeviceControlProfile& p, int w, int h, float scale, const DeviceControlView& view={}) {
    return int(std::lround((h+deviceControlsHeight(p,w,view))*scale));
}

void deviceEmulatorKeys(const DeviceControlProfile& p, int w, int h, bool smartphone, bool phone) {
    const DeviceControlView view;
    auto at=[&](int x,int y,const DeviceControlView& v={}) {return deviceControlAt(p,w,h,x,y,v);};
    std::set<int> keys;
    for(size_t i=0;i<p.count;++i) {
        const auto& b=p.buttons[i];
        assert(keys.insert(b.key).second);
        assert(b.bounds.x>=0 && b.bounds.x+b.bounds.w<=p.width && b.bounds.y>=0 && b.bounds.y+b.bounds.h<=p.height);
        const auto r=deviceButtonRect(p,b,w,h,view);
        assert(r.x>=0 && r.x+r.w<=w && r.y>=h);
        // Every key, the five-way's parts included, hits at its middle.
        if(at(r.x+r.w/2,r.y+r.h/2)!=b.key)std::fprintf(stderr,"%dx%d key %d at %d,%d: %d\n",w,h,b.key,r.x+r.w/2,r.y+r.h/2,at(r.x+r.w/2,r.y+r.h/2));
        assert(at(r.x+r.w/2,r.y+r.h/2)==b.key);
        for(size_t j=i+1;j<p.count;++j) {
            SDL_Rect overlap;
            if(!deviceNavigatorButton(p,b) && !deviceNavigatorButton(p,p.buttons[j]))
                assert(!SDL_IntersectRect(&b.bounds,&p.buttons[j].bounds,&overlap));
        }
    }
    const float s=float(w)/p.width;
    auto unit=[&](float ux,float uy) {return at(int(ux*s),h+int(uy*s));};
    const float c=p.width*0.5f;
    // The bar spans the screen; nothing hits at its far corners, below the keys or between the soft keys.
    assert(deviceControlsWidth(p,w)==w && unit(1,p.height-3)==keyInvalid && unit(p.width-2,p.height-3)==keyInvalid);
    if(s>=0.9f)assert(unit(c,18)==keyInvalid);
    if(!smartphone) {
        assert(p.count==(phone ? 11u : 9u));
        assert(deviceControlsHeight(p,w)==int(std::ceil(164*s)));
        // The soft keys sit at the far left and right, level with the pod's top row, clear of it.
        assert(unit(54,50)==deviceEmulatorKey(0) && unit(p.width-54,50)==deviceEmulatorKey(1));
        assert(unit(103,50)==keyInvalid && unit(p.width-103,50)==keyInvalid && unit(54,85)==keyInvalid);
        // App Launch over Talk and End, with a seam between them; Classic's lower plates are blank.
        assert(unit(c-92,50)==keyIdHard1 && unit(c+92,50)==keyIdHard2);
        assert(unit(c-92,108)==(phone ? deviceEmulatorKey(2) : keyInvalid));
        assert(unit(c+92,108)==(phone ? deviceEmulatorKey(3) : keyInvalid));
        if(s>=0.9f)assert(unit(c-92,79)==keyInvalid && unit(c-59.5f,50)==keyInvalid);
        // Outside the pod.
        assert(unit(c-150,90)==keyInvalid && unit(c+150,90)==keyInvalid && unit(c,152)==keyInvalid);
    } else {
        assert(p.count==23u && deviceControlsHeight(p,w)==int(std::ceil(550*s)));
        assert(unit(c-190,37)==deviceEmulatorKey(0) && unit(c+190,37)==deviceEmulatorKey(1));
        if(s>=0.9f)assert(unit(c-190,57)==keyInvalid && unit(c-142,37)==keyInvalid);
        assert(unit(c-190,82)==keyIdHome && unit(c+190,82)==keyIdBack);
        assert(unit(c-190,160)==deviceEmulatorKey(2) && unit(c+190,160)==deviceEmulatorKey(3));
        // The keypad: three columns in four rows, gaps between them.
        for(int i=0;i<12;++i) {
            const auto& r=p.buttons[11+i].bounds;
            assert(p.buttons[11+i].key==deviceEmulatorKey(4+i) && p.buttons[11+i].section==DeviceControlSection::keyboard);
            assert(r.y==232+76*(i/3) && r.y>=deviceEmulatorKeypadTop);
            if(i%3)assert(r.x>p.buttons[10+i].bounds.x+p.buttons[10+i].bounds.w);
        }
        if(s>=0.9f)assert(unit(c,305)==keyInvalid && unit(c-89,270)==keyInvalid);
        // Hiding the keypad takes its rows off and nothing there hits.
        DeviceControlView hidden;hidden.keyboard=false;
        assert(deviceControlsHeight(p,w,hidden)==int(std::ceil(deviceEmulatorKeypadTop*s)));
        assert(at(int(c*s),h+int(270*s))==deviceEmulatorKey(5) && at(int(c*s),h+int(270*s),hidden)==keyInvalid);
    }
    // The five-way: each arrow near its edge and Enter in the middle.
    const auto& n=p.navigator;
    assert(unit(n.x+n.w*0.5f,n.y+6)==keyIdUp && unit(n.x+n.w*0.5f,n.y+n.h-6)==keyIdDown);
    assert(unit(n.x+6,n.y+n.h*0.5f)==keyIdLeft && unit(n.x+n.w-6,n.y+n.h*0.5f)==keyIdRight);
    assert(unit(n.x+n.w*0.5f,n.y+n.h*0.5f)==keyIdSelect);
    // The bar left out takes nothing.
    DeviceControlView bare;bare.bare=true;
    assert(deviceControlAt(p,w,h,int(c*s),h+int(50*s),bare)==keyInvalid);
}

void deviceEmulatorHeld(const DeviceControlProfile& p, int w, int h, const DeviceButton& button) {
    const int iw=w,ih=profileHeight(p,w,h,1);
    Image a(iw,ih),b(iw,ih);
    drawProfile(a,p,w,h,1,0);
    drawProfile(b,p,w,h,1,deviceKeyBit(button.key));
    // The five-way's parts shade across their own part of the ring.
    const SDL_Rect r=deviceNavigatorButton(p,button) && button.key!=keyIdSelect
        ? deviceButtonRect(p,{keyIdSelect,p.navigator,"",DeviceControlIcon::select},w,h) : deviceButtonRect(p,button,w,h);
    int changed=0,stray=0;
    for(int y=0;y<ih;++y)for(int x=0;x<iw;++x) {
        const auto pa=a.at(x,y),pb=b.at(x,y);
        if(pa.r==pb.r && pa.g==pb.g && pa.b==pb.b)continue;
        if(x>=r.x-3 && x<r.x+r.w+3 && y>=r.y-3 && y<r.y+r.h+3)++changed;
        else ++stray;
    }
    if(changed<=20 || stray)std::fprintf(stderr,"%dx%d key %d: changed %d stray %d\n",w,h,button.key,changed,stray);
    assert(changed>20 && stray==0);
}

void deviceEmulatorColours() {
    const auto& p=deviceEmulatorControls(DeviceEmulatorKind::pocketPcPhone,480,640);
    Image image(480,profileHeight(p,480,640,1));
    drawProfile(image,p,480,640,1,0);
    auto pixel=[&](int x,int y) {return image.at(x,640+y);};
    auto count=[&](SDL_Rect r,auto test) {
        int n=0;
        for(int y=r.y;y<r.y+r.h;++y)for(int x=r.x;x<r.x+r.w;++x)if(test(image.at(x,640+y)))++n;
        return n;
    };
    // Thin dark band, nothing over it, light soft key, silver body, light pod and keys, the backdrop
    // past the lower corners.
    for(int x=0;x<480;x+=4)assert(brightness(pixel(x,3))<330);
    assert(brightness(pixel(54,45))>560);
    const auto body=pixel(40,120);
    assert(brightness(body)>590 && brightness(body)<680 && std::abs(body.r-body.b)<8);
    assert(brightness(pixel(150,50))>540 && brightness(pixel(1,163))<120);
    // The handsets: green on Talk, red on End, dark ink on App Launch.
    assert(count({116,82,64,52},[](SDL_Color c) {return c.g>c.r+50 && c.g>c.b+50;})>40);
    assert(count({300,82,64,52},[](SDL_Color c) {return c.r>c.g+70 && c.r>c.b+70;})>40);
    assert(count({116,26,64,50},[](SDL_Color c) {return brightness(c)<250;})>40);
    // Smartphone keypad legends: dark ink on a light key.
    const auto& sp=deviceEmulatorControls(DeviceEmulatorKind::smartphone,240,320);
    Image phone(480,profileHeight(sp,240,320,2));
    drawProfile(phone,sp,240,320,2,0);
    int ink=0;
    for(int y=(320+116)*2;y<(320+151)*2;++y)for(int x=80*2;x<160*2;++x)if(brightness(phone.at(x,y))<250)++ink;
    assert(ink>60);
    assert(brightness(phone.at(120*2,(320+125)*2))>360);
    for(int x=0;x<480;x+=4)assert(brightness(phone.at(x,320*2+6))<330);
}

void deviceEmulator(const std::string& out) {
    assert(deviceArt("microsoft-device-emulator")==DeviceArt::deviceEmulator);
    using K=DeviceEmulatorKind;
    // Portrait and square screens take the 480-unit bar, 4:3 landscape the 640 one, wider the 800 one.
    for(auto kind:{K::pocketPc,K::pocketPcPhone,K::smartphone}) {
        const auto style=kind==K::smartphone ? DeviceControlStyle::deviceEmulatorSmartphone : DeviceControlStyle::deviceEmulator;
        for(auto s:deScreens) {
            const auto& p=deviceEmulatorControls(kind,s.w,s.h);
            assert(p.style==style && p.unit==2);
            assert(p.width==(s.w<=s.h ? 480 : s.w*3<s.h*5 ? 640 : 800));
        }
    }
    assert(&deviceControls(DeviceArt::deviceEmulator)==&deviceEmulatorControls(K::pocketPcPhone,240,320));
    // The view's skin overrides the device's own art.
    DeviceControlView view;view.deviceEmulator=DeviceEmulatorSkin{K::smartphone,176,220};
    assert(&deviceControls(deviceTypeTreo650,view)==&deviceEmulatorControls(K::smartphone,176,220));
    view.bare=true;
    assert(deviceControls(deviceTypeTreo650,view).count==0);

    for(auto kind:{K::pocketPc,K::pocketPcPhone})
        for(auto s:deScreens)deviceEmulatorKeys(deviceEmulatorControls(kind,s.w,s.h),s.w,s.h,false,kind==K::pocketPcPhone);
    for(auto s:spScreens)deviceEmulatorKeys(deviceEmulatorControls(K::smartphone,s.w,s.h),s.w,s.h,true,true);
    for(auto s:{Screen{480,640},Screen{800,480}}) {
        const auto& p=deviceEmulatorControls(K::pocketPcPhone,s.w,s.h);
        for(size_t i=0;i<p.count;++i)deviceEmulatorHeld(p,s.w,s.h,p.buttons[i]);
    }
    {
        const auto& p=deviceEmulatorControls(K::smartphone,480,640);
        for(size_t i=0;i<p.count;++i)deviceEmulatorHeld(p,480,640,p.buttons[i]);
    }
    deviceEmulatorColours();

    if(out.empty())return;
    auto render=[&](const char* name,K kind,Screen s) {
        const auto& p=deviceEmulatorControls(kind,s.w,s.h);
        const std::string base=out+"/device-emulator-"+name+"-"+std::to_string(s.w)+"x"+std::to_string(s.h);
        for(float scale:{1.f,2.f}) {
            Image image(int(s.w*scale),profileHeight(p,s.w,s.h,scale));
            drawProfile(image,p,s.w,s.h,scale,0);
            image.save(base+"-"+std::to_string(int(scale))+"x.png");
        }
        Image image(s.w*2,profileHeight(p,s.w,s.h,2));
        drawProfile(image,p,s.w,s.h,2,deviceKeyBit(keyIdHard1)|deviceKeyBit(keyIdLeft)|deviceKeyBit(deviceEmulatorKey(2))|
                                      deviceKeyBit(deviceEmulatorKey(8)));
        image.save(base+"-held-2x.png");
        if(p.keyboardHeight) {
            DeviceControlView hidden;hidden.keyboard=false;
            Image image(s.w*2,profileHeight(p,s.w,s.h,2,hidden));
            drawProfile(image,p,s.w,s.h,2,0,hidden);
            image.save(base+"-no-keypad-2x.png");
        }
    };
    for(auto s:deScreens) {
        render("pocket-pc",K::pocketPc,s);
        render("pocket-pc-phone",K::pocketPcPhone,s);
    }
    for(auto s:spScreens)render("smartphone",K::smartphone,s);
}
}

int main(int argc, char** argv) {
    const std::string out=argc>1 ? argv[1] : "";
    hp360lx(out);
    ipaqRenders(out);
    deviceEmulator(out);
    std::puts("wince art ok");
}
