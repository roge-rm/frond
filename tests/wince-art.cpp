// Art for Windows CE devices: the HP 360LX's key geometry, hit testing, hidden keyboard, held keys
// and colours. With an output folder it also writes preview PNGs of the 360LX and the iPAQs: each
// whole at 1x, 2x and 3x, with a key held, and with the keyboard hidden and the bar left out.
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
}

int main(int argc, char** argv) {
    const std::string out=argc>1 ? argv[1] : "";
    hp360lx(out);
    ipaqRenders(out);
    std::puts("wince art ok");
}
