#include "DeviceControls.h"
#include "CjkGlyphs.h"
#include "AttentionState.h"
#include "SiboControls.h"
#include <algorithm>
#include <array>
#include <optional>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <tuple>
#include <vector>

namespace {
struct Rgb { float r, g, b; };
Rgb mix(Rgb a, Rgb b, float t) {return {a.r+(b.r-a.r)*t,a.g+(b.g-a.g)*t,a.b+(b.b-a.b)*t};}
Rgb operator*(Rgb a, float k) {return {a.r*k,a.g*k,a.b*k};}
Rgb operator+(Rgb a, Rgb b) {return {a.r+b.r,a.g+b.g,a.b+b.b};}
float clamp01(float v) {return std::min(1.f,std::max(0.f,v));}
float segment(float x, float y, float ax, float ay, float bx, float by) {
    const float px=x-ax,py=y-ay,qx=bx-ax,qy=by-ay;
    const float t=clamp01((px*qx+py*qy)/(qx*qx+qy*qy));
    return std::hypot(px-qx*t,py-qy*t);
}
float ring(float x, float y, float cx, float cy, float radius) {
    return std::fabs(std::hypot(x-cx,y-cy)-radius);
}
float ellipse(float x, float y, float rx, float ry) {
    const float k0=std::hypot(x/rx,y/ry),k1=std::hypot(x/(rx*rx),y/(ry*ry));
    return k1>0 ? std::fabs(k0*(k0-1)/k1) : rx;
}
// Signed distance to a rectangle given by its corners; negative inside.
float box(float x, float y, float x0, float y0, float x1, float y1) {
    const float qx=std::fabs(x-(x0+x1)*0.5f)-(x1-x0)*0.5f,qy=std::fabs(y-(y0+y1)*0.5f)-(y1-y0)*0.5f;
    return std::hypot(std::max(qx,0.f),std::max(qy,0.f))+std::min(std::max(qx,qy),0.f);
}
// Signed distance to a simple polygon, any winding or shape; negative inside.
template <size_t N>
float polygon(float x, float y, const std::array<std::array<float,2>,N>& p) {
    float d=1e9f,sign=1;
    for(size_t i=0,j=N-1;i<N;j=i++) {
        const auto& a=p[i];const auto& b=p[j];
        d=std::min(d,segment(x,y,a[0],a[1],b[0],b[1]));
        const bool c0=y>=a[1],c1=y<b[1],c2=(b[0]-a[0])*(y-a[1])>(b[1]-a[1])*(x-a[0]);
        if((c0 && c1 && c2) || (!c0 && !c1 && !c2))sign=-sign;
    }
    return sign*d;
}
// Distance to a circular arc running clockwise on screen from angle a0 to a1, in radians.
float arc(float x, float y, float cx, float cy, float r, float a0, float a1) {
    const float tau=6.2831853f;
    float a=std::atan2(y-cy,x-cx);
    while(a<a0)a+=tau;
    while(a>=a0+tau)a-=tau;
    if(a<=a1)return std::fabs(std::hypot(x-cx,y-cy)-r);
    return std::min(std::hypot(x-cx-r*std::cos(a0),y-cy-r*std::sin(a0)),
                    std::hypot(x-cx-r*std::cos(a1),y-cy-r*std::sin(a1)));
}
float degrees(float d) {return d*0.017453293f;}

// Distance to the thin line icons on the app keys, in strip units from the key centre.
float iconDistance(DeviceControlIcon icon, float x, float y) {
    float d=1e9f;
    auto line=[&](float ax,float ay,float bx,float by) {d=std::min(d,segment(x,y,ax,ay,bx,by));};
    switch(icon) {
        case DeviceControlIcon::home:
            line(-7,-0.5f,0,-7);line(0,-7,7,-0.5f);line(-5,-2.2f,-5,6);line(5,-2.2f,5,6);
            line(-5,6,5,6);line(-1.6f,6,-1.6f,1.8f);line(-1.6f,1.8f,1.6f,1.8f);line(1.6f,1.8f,1.6f,6);
            break;
        case DeviceControlIcon::calendar: {
            // A small grid with a clock face over its lower-left corner.
            const float cx=-3.6f,cy=2.6f,r=4.2f;
            if(std::hypot(x-cx,y-cy)>r+1.4f) {
                line(-2,-6,7.5f,-6);line(7.5f,-6,7.5f,4.5f);line(-2,4.5f,7.5f,4.5f);line(-2,-6,-2,4.5f);
                line(1.2f,-6,1.2f,4.5f);line(4.4f,-6,4.4f,4.5f);line(-2,-2.5f,7.5f,-2.5f);line(-2,1,7.5f,1);
            }
            d=std::min(d,ring(x,y,cx,cy,r));line(cx,cy,cx,cy-2.4f);line(cx,cy,cx+1.8f,cy);
            break;
        }
        case DeviceControlIcon::contacts: {
            const SDL_Rect card{-8,-6,16,12};
            d=std::min(d,std::fabs(deviceRoundedDistance(card,1.5f,x,y)));
            d=std::min(d,ring(x,y,-3.6f,-1.6f,1.9f));
            if(y<=4.4f)d=std::min(d,ring(x,y,-3.6f,4.4f,3.1f));
            line(1,-2.6f,5.6f,-2.6f);line(1,0.6f,5.6f,0.6f);line(1,3.6f,4.4f,3.6f);
            break;
        }
        case DeviceControlIcon::web:
            d=std::min(d,ring(x,y,0,0,7));d=std::min(d,ellipse(x,y,3,7));
            line(-7,0,7,0);line(0,-7,0,7);line(-6,-3.6f,6,-3.6f);line(-6,3.6f,6,3.6f);
            break;
        case DeviceControlIcon::tasks:
            // Two list rows: a ticked row and an open box, each with a line of text.
            line(-7.5f,-3.6f,-5.6f,-1.6f);line(-5.6f,-1.6f,-2.2f,-6.2f);line(0.5f,-3.4f,7.5f,-3.4f);
            d=std::min(d,std::fabs(box(x,y,-7.3f,1.6f,-3,5.9f)));line(0.5f,3.8f,7.5f,3.8f);
            break;
        case DeviceControlIcon::notes:
            // A handwritten loop and a pen stroke.
            d=arc(x,y,-2.6f,0.4f,4.6f,degrees(-30),degrees(250));
            d=std::min(d,arc(x,y,-1.6f,1,2.2f,degrees(140),degrees(330)));
            line(-1.6f+2.2f*std::cos(degrees(330)),1+2.2f*std::sin(degrees(330)),
                 -2.6f+4.6f*std::cos(degrees(-30)),0.4f+4.6f*std::sin(degrees(-30)));
            line(3,5.2f,8,-5.2f);
            break;
        case DeviceControlIcon::media: {
            // A camera seen from the front: body, viewfinder bump, lens and flash.
            const SDL_Rect body{-8,-4,16,11};
            d=std::fabs(deviceRoundedDistance(body,1.6f,x,y));
            if(y<-4) {line(-5.6f,-4,-5,-6.4f);line(-5,-6.4f,-1.6f,-6.4f);line(-1.6f,-6.4f,-1,-4);}
            d=std::min(d,ring(x,y,2.4f,1.6f,2.9f));
            d=std::min(d,std::hypot(x+4.6f,y+0.8f)-0.6f);
            break;
        }
        case DeviceControlIcon::music: {
            // Two beamed eighth notes with filled heads.
            line(-2.2f,3.6f,-2.2f,-5.4f);line(5,2.2f,5,-6.8f);
            line(-2.2f,-5.4f,5,-6.8f);d=std::min(d,segment(x,y,-2.2f,-4.2f,5,-5.6f)-0.3f);
            for(auto [hx,hy]:{std::pair<float,float>{-4.3f,4},{2.9f,2.6f}}) {
                // Heads tilt up to the right.
                const float c=0.9397f,sn=-0.342f,u=(x-hx)*c-(y-hy)*sn,v=(x-hx)*sn+(y-hy)*c;
                const float k=std::hypot(u/2.3f,v/1.6f);
                d=std::min(d,k<=1 ? 0.f : ellipse(u,v,2.3f,1.6f));
            }
            break;
        }
        case DeviceControlIcon::phone: {
            // A telephone handset lying diagonally, the ear and mouth cups facing up and right.
            const float cx=6.4f,cy=-6.4f,r=10.8f;
            d=arc(x,y,cx,cy,r,degrees(98),degrees(172))-0.8f;
            for(float a:{degrees(98),degrees(172)}) {
                const float ex=cx+r*std::cos(a),ey=cy+r*std::sin(a);
                d=std::min(d,segment(x,y,ex,ey,ex-std::cos(a)*2.6f,ey-std::sin(a)*2.6f)-1.7f);
            }
            break;
        }
        case DeviceControlIcon::memo: {
            // A note pad with lines of writing and a pencil across its corner.
            const float px0=7.8f,py0=-7.8f,px1=1.2f,py1=0.6f;
            const float pencil=segment(x,y,px0,py0,px1,py1);
            if(pencil>2.4f) {
                d=std::fabs(box(x,y,-7,-5.6f,3.4f,7.4f));
                line(-7,-5.6f,3.4f,-5.6f);line(-7,-4.4f,3.4f,-4.4f);
                for(float row:{-1.6f,1.4f,4.4f})line(-5,row,1.6f,row);
            }
            d=std::min(d,pencil-0.9f);
            const std::array<std::array<float,2>,3> tip{{{0.2f,-0.6f},{2.4f,1.6f},{-0.8f,2.6f}}};
            d=std::min(d,polygon(x,y,tip));
            break;
        }
        case DeviceControlIcon::graffiti:
            // A pen writing a looped stroke.
            d=arc(x,y,-3.4f,2.2f,3,degrees(60),degrees(330));
            line(-3.4f+3*std::cos(degrees(60)),2.2f+3*std::sin(degrees(60)),3,5.6f);
            line(7.4f,-7.4f,1.6f,-1.6f);
            d=std::min(d,segment(x,y,6.2f,-6.2f,2.6f,-2.6f)-1.1f);
            line(1.6f,-1.6f,0.4f,0.4f);
            break;
        case DeviceControlIcon::back:
            // A U-turn arrow pointing back to the left.
            d=arc(x,y,1,0,4.6f,degrees(-90),degrees(90));
            line(1,-4.6f,-6,-4.6f);line(1,4.6f,-3,4.6f);
            line(-6,-4.6f,-2.8f,-7.8f);line(-6,-4.6f,-2.8f,-1.4f);
            break;
        case DeviceControlIcon::inbox:
            // An envelope with its flap folded down to the middle.
            d=std::fabs(box(x,y,-7.5f,-5,7.5f,5.5f));
            line(-7.5f,-5,0,1);line(0,1,7.5f,-5);
            break;
        case DeviceControlIcon::start:
            // A menu: three lines, each with a dot before it.
            for(float row:{-4.5f,0.f,4.5f}) {
                d=std::min(d,std::hypot(x+6,y-row)-1.1f);
                line(-2.6f,row,6.5f,row);
            }
            break;
        case DeviceControlIcon::ok:
            // "OK" in a ring.
            d=ring(x,y,0,0,8);
            d=std::min(d,ellipse(x+2.9f,y,2.2f,3.4f));
            line(1.6f,-3.4f,1.6f,3.4f);line(1.6f,0.4f,5,-3.4f);line(2.6f,-0.6f,5,3.4f);
            break;
        case DeviceControlIcon::wireless:
            // A dot sending waves both ways.
            d=std::hypot(x,y)-1.6f;
            for(float r:{4.4f,7.6f}) {
                d=std::min(d,arc(x,y,0,0,r,degrees(-45),degrees(45)));
                d=std::min(d,arc(x,y,0,0,r,degrees(135),degrees(225)));
            }
            break;
        case DeviceControlIcon::taskSwitch: {
            // A hook curling round from the lower right to an arrowhead at the upper right.
            d=arc(x,y,-0.5f,0.5f,6.5f,degrees(30),degrees(300));
            const float tx=-0.5f+6.5f*std::cos(degrees(300)),ty=0.5f+6.5f*std::sin(degrees(300));
            const float ux=-std::sin(degrees(300)),uy=std::cos(degrees(300));
            line(tx,ty,tx-3.6f*ux-2.8f*uy,ty-3.6f*uy+2.8f*ux);
            line(tx,ty,tx-3.6f*ux+2.8f*uy,ty-3.6f*uy-2.8f*ux);
            break;
        }
        case DeviceControlIcon::today:
            // A tall box holding three stacked bars, like the rows of the Today screen.
            d=std::fabs(box(x,y,-6,-7.5f,6,7.5f));
            for(float top:{-5.f,-1.4f,2.2f})d=std::min(d,std::fabs(box(x,y,-3.6f,top,3.6f,top+2.8f)));
            break;
        case DeviceControlIcon::menu: {
            // A pull-down: a title bar with a small arrow cut out, over three lines.
            const std::array<std::array<float,2>,3> arrow{{{3.4f,-6.4f},{6.6f,-6.4f},{5,-4.6f}}};
            d=std::max(box(x,y,-7.5f,-7.5f,7.5f,-3.5f),-polygon(x,y,arrow));
            for(float row:{-0.5f,2.8f,6.1f})line(-6,row,6,row);
            break;
        }
        case DeviceControlIcon::phoneEnd: {
            // A handset with the power mark over its upper left.
            const float cx=8.4f,cy=-3.4f,r=10.8f;
            d=arc(x,y,cx,cy,r,degrees(105),degrees(165))-0.8f;
            for(float a:{degrees(105),degrees(165)}) {
                const float ex=cx+r*std::cos(a),ey=cy+r*std::sin(a);
                d=std::min(d,segment(x,y,ex,ey,ex-std::cos(a)*2.6f,ey-std::sin(a)*2.6f)-1.7f);
            }
            d=std::min(d,arc(x,y,-3.2f,-3.6f,3.6f,degrees(-60),degrees(240)));
            line(-3.2f,-8.4f,-3.2f,-4);
            break;
        }
        case DeviceControlIcon::rotate: {
            // Three quarters of a circle turning clockwise, the arrowhead at its end.
            d=arc(x,y,0,0,6,degrees(-60),degrees(200));
            const float a=degrees(200),tx=6*std::cos(a),ty=6*std::sin(a);
            // The way it turns (u) and out from the centre (n); the barbs reach back either side.
            const float ux=-std::sin(a),uy=std::cos(a),nx=std::cos(a),ny=std::sin(a);
            line(tx,ty,tx-3.2f*ux+3.2f*nx,ty-3.2f*uy+3.2f*ny);
            line(tx,ty,tx-3.2f*ux-3.2f*nx,ty-3.2f*uy-3.2f*ny);
            break;
        }
        case DeviceControlIcon::contextMenu:
            // A pop-up list beside the point it was opened from.
            d=std::fabs(box(x,y,-4,-6.5f,7.5f,7));
            for(float row:{-3.2f,0.3f,3.8f})line(-1.6f,row,5,row);
            d=std::min(d,std::hypot(x+7,y+6.5f)-1.4f);
            break;
        case DeviceControlIcon::close:
            line(-5.5f,-5.5f,5.5f,5.5f);line(-5.5f,5.5f,5.5f,-5.5f);
            break;
        case DeviceControlIcon::calendarGrid:
            // A month grid, five columns by four rows.
            d=std::fabs(box(x,y,-7.5f,-6,7.5f,6));
            for(float gx:{-4.5f,-1.5f,1.5f,4.5f})line(gx,-6,gx,6);
            for(float gy:{-3.f,0.f,3.f})line(-7.5f,gy,7.5f,gy);
            break;
        case DeviceControlIcon::photos:
            // A picture frame holding two hills and a small sun.
            d=std::fabs(box(x,y,-7.5f,-6,7.5f,6));
            line(-7.5f,4.4f,-2.6f,-1);line(-2.6f,-1,0.6f,2.4f);line(0.6f,2.4f,3.4f,-0.4f);line(3.4f,-0.4f,7.5f,3.6f);
            d=std::min(d,ring(x,y,3.4f,-3,1.3f));
            break;
        case DeviceControlIcon::screen:
            // A sun: a ring with eight short rays, for the screen light.
            d=ring(x,y,0,0,3);
            for(int n=0;n<8;++n) {
                const float c=std::cos(degrees(45*n)),sn=std::sin(degrees(45*n));
                line(5*c,5*sn,7.5f*c,7.5f*sn);
            }
            break;
        case DeviceControlIcon::files:
            // A folder with its tab at the upper left.
            d=std::fabs(box(x,y,-7.5f,-3.5f,7.5f,6));
            line(-7.5f,-3.5f,-7.5f,-6);line(-7.5f,-6,-2.2f,-6);line(-2.2f,-6,-0.6f,-3.5f);
            break;
        case DeviceControlIcon::favorites: {
            // A five-pointed star's outline.
            float px=0,py=-7.5f;
            for(int n=1;n<=10;++n) {
                const float a=degrees(-90+36*n),r=n%2 ? 3.1f : 7.5f;
                const float qx=r*std::cos(a),qy=r*std::sin(a);
                line(px,py,qx,qy);px=qx;py=qy;
            }
            break;
        }
        default: break;
    }
    return d;
}

// Fine printed or moulded speckle, -0.5 to 0.5, on a half-unit grid.
float speckle(float x, float y) {
    uint32_t h=uint32_t(int(std::floor(x*2)))*73856093u^uint32_t(int(std::floor(y*2)))*19349663u;
    h^=h>>13;h*=0x5bd1e995u;h^=h>>15;
    return (h&1023u)/1023.f-0.5f;
}

// Float RGB image of the strip at device pixels; shapes are given in strip units.
class Canvas {
 public:
    Canvas(int width, int height, float scale)
        : w(int(std::lround(width*scale))), h(int(std::lround(height*scale))), s(scale), pixels(size_t(w)*h) {}
    float edge(float distance) const {return clamp01(0.5f-distance*s);}
    template <class Cover, class Colour>
    void paint(float x0, float y0, float x1, float y1, Cover cover, Colour colour) {
        if(turned) {
            // Turned a quarter anticlockwise: y runs left to right along the canvas, x up it.
            const float xa=std::max(x0,clipLeft),xb=std::min(x1,clipRight);
            y0=std::max(y0,clipTop);y1=std::min(y1,clipBottom);
            const int X0=std::max(0,int(std::floor((y0+originY)*s))),X1=std::min(w,int(std::ceil((y1+originY)*s)));
            const int Y0=std::max(0,int(std::floor(-(xb+originX)*s))),Y1=std::min(h,int(std::ceil(-(xa+originX)*s)));
            for(int Y=Y0;Y<Y1;++Y)for(int X=X0;X<X1;++X) {
                const float x=-(Y+0.5f)/s-originX,y=(X+0.5f)/s-originY,c=cover(x,y);
                if(c<=0)continue;
                auto& p=pixels[size_t(Y)*w+X];p=mix(p,colour(x,y,p),std::min(c,1.f));
            }
            return;
        }
        const int X0=std::max(left,int(std::floor((std::max(x0,clipLeft)+originX)*s))),X1=std::min(left+w,int(std::ceil((std::min(x1,clipRight)+originX)*s)));
        const int Y0=std::max(top,int(std::floor((std::max(y0,clipTop)+originY)*s))),
                  Y1=std::min(top+h,int(std::ceil((std::min(y1,clipBottom)+originY)*s)));
        for(int Y=Y0;Y<Y1;++Y)for(int X=X0;X<X1;++X) {
            const float x=(X+0.5f)/s-originX,y=(Y+0.5f)/s-originY;
            if(y<clipTop || y>=clipBottom)continue;
            const float c=cover(x,y);
            if(c<=0)continue;
            auto& p=pixels[size_t(Y-top)*w+X-left];p=mix(p,colour(x,y,p),std::min(c,1.f));
        }
    }
    // Keeps only the pixels of these units, to paint a patch of the art again. Upright only.
    void window(float x0, float y0, float x1, float y1) {
        const int X0=std::max(0,int(std::floor((x0+originX)*s))),X1=std::min(w,int(std::ceil((x1+originX)*s)));
        const int Y0=std::max(0,int(std::floor((y0+originY)*s))),Y1=std::min(h,int(std::ceil((y1+originY)*s)));
        left=X0;top=Y0;w=std::max(0,X1-X0);h=std::max(0,Y1-Y0);
        pixels.assign(size_t(w)*h,Rgb{0,0,0});
    }
    int w, h;
    // The canvas pixel the first one kept is, when it holds only a patch.
    int left{0}, top{0};
    float s;
    float originX{0},originY{0};
    float clipLeft{-1e9f},clipRight{1e9f};
    // Rows outside these aren't painted, in the same units as y.
    float clipTop{-1e9f},clipBottom{1e9f};
    // Upright, a pixel is at x=(X+0.5)/s-originX, y=(Y+0.5)/s-originY; turned, at
    // x=-(Y+0.5)/s-originX, y=(X+0.5)/s-originY.
    bool turned{false};
    std::vector<Rgb> pixels;
};

// Colours of a five-way: a raised outer rim, a dished face sloping down to the select pill.
struct NavigatorLook {
    Rgb seam, rimTop, rimBottom, faceTop, faceBottom, highlight;
    float rimWidth, shadow, dish, held;
    Rgb groove, pillTop, pillBottom, pillEdge;
};

// How far a five-way point belongs to the held directions, 0 to 1, blended softly across the
// diagonals; the hit test splits them hard along the same lines.
float navigatorHeld(const SDL_Rect& n, float x, float y, DeviceKeyMask pressed) {
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float dx=x-n.x-n.w*0.5f,dy=y-n.y-n.h*0.5f;
    const float across=(std::fabs(dx)*n.h-std::fabs(dy)*n.w)/std::hypot(float(n.w),float(n.h));
    const float sideways=clamp01(0.5f+across/6);
    return sideways*float(down(dx<0 ? keyIdLeft : keyIdRight))+(1-sideways)*float(down(dy<0 ? keyIdUp : keyIdDown));
}

void paintNavigator(Canvas& canvas, const DeviceControlProfile& profile, int ox, DeviceKeyMask pressed,
                    const NavigatorLook& look) {
    SDL_Rect nav=profile.navigator,pill=profile.select;
    nav.x+=ox;pill.x+=ox;
    const float pr=profile.selectCorner>0 ? profile.selectCorner : pill.h*0.5f;
    const float cy=nav.y+nav.h*0.5f;
    const float x0=nav.x-4,y0=nav.y-3,x1=nav.x+nav.w+4,y1=nav.y+nav.h+5;
    auto dn=[&](float x,float y) {return deviceNavigatorDistance(profile,nav,x,y);};
    auto dp=[&](float x,float y) {return deviceRoundedDistance(pill,pr,x,y);};
    // Soft drop shadow and a dark seam round the ring.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2.5f-dn(x,y-1.8f))/5)*look.shadow;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dn(x,y)-1.4f);},
                 [&](float,float,Rgb) {return look.seam;});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dn(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-nav.y)/nav.h),d=dn(x,y);
        Rgb c=mix(look.faceTop,look.faceBottom,t);
        // Raised bevelled rim rolling off at the outer edge, with a fine line where it meets the face.
        const float rim=clamp01(0.5f+(d+look.rimWidth)*canvas.s/1.5f);
        c=mix(c,mix(look.rimTop,look.rimBottom,t),rim);
        c=c*(1-0.25f*clamp01(1+d/1.2f))*(1-0.22f*canvas.edge(std::fabs(d+look.rimWidth)-0.35f));
        // The dish: its upper slope faces away from the light, the lower slope towards it.
        const float slope=std::pow(clamp01(1-(dp(x,y)-2)/10),1.5f)*(1-rim);
        c=c*(1+look.dish*slope*std::max(-1.f,std::min(1.f,(y-cy)/(nav.h*0.35f))));
        return c*(1-(1-look.held)*navigatorHeld(nav,x,y,pressed));
    });
    // A thin highlight along the top of the rim.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dn(x,y)+0.7f)-0.35f)*0.6f*clamp01((cy-y)/(nav.h*0.5f))*
               (1-navigatorHeld(nav,x,y,pressed)*0.7f);
    },[&](float,float,Rgb) {return look.highlight;});
    // Groove round the pill-shaped select key; holding it presses it in.
    const bool held=(pressed&deviceKeyBit(keyIdSelect))!=0;
    const float sink=held ? 0.8f : 0;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y)-1.8f);},
                 [&](float,float y,Rgb) {return mix(look.groove,look.groove*1.6f,clamp01((y-pill.y)/pill.h));});
    auto pillDistance=[&](float x,float y) {return dp(x,y-sink)+0.3f;};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(pillDistance(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-pill.y-sink)/pill.h);
        Rgb c=mix(look.pillTop,look.pillBottom,t);
        const float r=std::hypot((x-pill.x-pill.w*0.5f)/(pill.w*0.5f),(y-pill.y-sink-pill.h*0.3f)/(pill.h*0.5f));
        c=c*(1+0.12f*clamp01(1-r));
        // Held: darker, with a shadow under the groove's top edge.
        return held ? c*(0.5f+0.2f*clamp01(-pillDistance(x,y-1.5f)/3)) : c;
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(pillDistance(x,y)+0.8f)-0.35f)*(held?0.15f:0.55f)*
               clamp01((pill.y+pill.h*0.5f-y)/(pill.h*0.5f));
    },[&](float,float,Rgb) {return look.pillEdge;});
}

// Behind the Palm 68k bodies, where the strip runs past a body's rounded lower edge.
const Rgb palmBackdrop{16,16,18};

// Signed distance to an ellipse round the origin, near enough for edges; negative inside.
float palmEllipse(float x, float y, float rx, float ry) {
    const float k0=std::hypot(x/rx,y/ry),k1=std::hypot(x/(rx*rx),y/(ry*ry));
    return k1>0 ? k0*(k0-1)/k1 : -std::min(rx,ry);
}

// A Palm body's lower edge in the strip: d is the body's outline, negative inside. The face
// darkens as it rolls under within turn units of the edge, a fine line of light runs along the
// turn, and the backdrop shows outside.
template <class D>
void paintPalmFoot(Canvas& canvas, float W, float y0, float H, D d, float turn, Rgb rim, float rimStrength=0.5f) {
    canvas.paint(0,y0,W,H,[&](float x,float y) {return float(d(x,y)>-turn);},[&](float x,float y,Rgb c) {
        const float t=clamp01(1+d(x,y)/turn);
        return c*(1-0.55f*t*t);
    });
    canvas.paint(0,y0,W,H,[&](float x,float y) {return canvas.edge(std::fabs(d(x,y)+turn*0.85f)-0.5f)*rimStrength;},
                 [&](float,float,Rgb) {return rim;});
    canvas.paint(0,y0,W,H,[&](float x,float y) {return canvas.edge(-d(x,y));},[](float,float,Rgb) {return palmBackdrop;});
}

// The flat-bottomed Palm bodies: the strip's lower edge with rounded corners at its ends.
auto palmBox(float W, float H, float corner) {
    return [=](float x, float y) {return deviceRoundedDistance(SDL_Rect{0,-200,int(W),int(H)+200},corner,x,y);};
}

// A body whose sides run straight down into rounded lower corners and a bottom edge bowing down
// by drop units in the middle, as one smooth outline; negative inside.
auto smoothChin(float W, float H, float drop, float corner) {
    return [=](float x, float y) {
        const float half=W*0.5f,t=(x-half)/half;
        const float slope=2*drop*t/half;
        const float side=std::max(-x,x-W),bottom=(y-(H-drop*t*t))/std::sqrt(1+slope*slope);
        const float qx=side+corner,qy=bottom+corner;
        return std::min(std::max(qx,qy),0.f)+std::hypot(std::max(qx,0.f),std::max(qy,0.f))-corner;
    };
}

// paintPalmFoot for a smoothChin body: the line of light runs along the bottom and round the
// corners, fading out as it climbs the sides.
void paintSmoothFoot(Canvas& canvas, float W, float y0, float H, float drop, float corner, float turn, Rgb rim,
                     float rimStrength=0.5f) {
    const auto d=smoothChin(W,H,drop,corner);
    canvas.paint(0,y0,W,H,[&](float x,float y) {return float(d(x,y)>-turn);},[&](float x,float y,Rgb c) {
        const float t=clamp01(1+d(x,y)/turn);
        return c*(1-0.55f*t*t);
    });
    canvas.paint(0,y0,W,H,[&](float x,float y) {
        const float t=(x-W*0.5f)/(W*0.5f),bottom=y-(H-drop*t*t),side=std::max(-x,x-W);
        return canvas.edge(std::fabs(d(x,y)+turn*0.85f)-0.5f)*rimStrength*clamp01((bottom-side)/corner+0.5f);
    },[&](float,float,Rgb) {return rim;});
    canvas.paint(0,y0,W,H,[&](float x,float y) {return canvas.edge(-d(x,y));},[](float,float,Rgb) {return palmBackdrop;});
}

void paintTxControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[&](float,float) {return 1.f;};
    auto shifted=[&](SDL_Rect r) {r.x+=int(ox);return r;};
    // Original vector artwork: satin near-black body, the screen's glass frame ending in a thin
    // join, then the step down to the key band at 12.
    const float step=12;
    canvas.paint(0,0,W,H,all,[&](float x,float y,Rgb) {
        Rgb c=y<step ? mix(Rgb{30,31,37},Rgb{25,26,32},y/step)
                     : mix(Rgb{27,28,34},Rgb{15,15,19},std::pow((y-step)/(H-step),1.2f));
        if(y>=step)c=c+Rgb{6,6,8}*std::exp(-std::pow((y-step-3)/3,2.f));
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.16f*t*t);
    });
    canvas.paint(0,0,W,5,[&](float,float y) {return canvas.edge(y-3.5f);},[](float,float,Rgb) {return Rgb{8,8,11};});
    canvas.paint(0,2,W,6,[&](float,float y) {return canvas.edge(std::fabs(y-4)-0.4f)*0.5f;},
                 [](float,float,Rgb) {return Rgb{64,66,76};});
    canvas.paint(0,step-1,W,step+2,[&](float,float y) {return canvas.edge(std::fabs(y-step+0.5f)-0.5f)*0.7f;},
                 [](float,float,Rgb) {return Rgb{84,88,98};});
    canvas.paint(0,step,W,step+3,[&](float,float y) {return canvas.edge(std::fabs(y-step-0.9f)-0.4f)*0.7f;},
                 [](float,float,Rgb) {return Rgb{5,5,7};});
    // Each pair of app keys sits in a shallow tray that runs in under the five-way.
    if(profile.navigator.w>0) {
        const SDL_Rect nav=shifted(profile.navigator);
        const auto& k0=profile.buttons[0].bounds;const auto& k3=profile.buttons[3].bounds;
        const float t0=step+4,t1=k0.y+k0.h+7;
        for(const auto& tray:{SDL_Rect{ox+k0.x-6,int(t0),nav.x+12-(ox+k0.x-6),int(t1-t0)},
                              SDL_Rect{nav.x+nav.w-12,int(t0),ox+k3.x+k3.w+6-(nav.x+nav.w-12),int(t1-t0)}}) {
            auto d=[&](float x,float y) {return deviceRoundedDistance(tray,10,x,y);};
            canvas.paint(tray.x-2,tray.y-2,tray.x+tray.w+2,tray.y+tray.h+3,[&](float x,float y) {return canvas.edge(d(x,y));},
                         [&](float,float y,Rgb c) {return c*(0.72f+0.12f*clamp01((y-tray.y)/tray.h));});
            canvas.paint(tray.x-2,tray.y-2,tray.x+tray.w+2,tray.y+tray.h+3,[&](float x,float y) {
                return canvas.edge(std::fabs(d(x,y)-0.6f)-0.45f)*clamp01(0.1f+(y-tray.y)/tray.h)*0.35f;
            },[](float,float,Rgb) {return Rgb{62,65,74};});
        }
    }
    // The sides run straight down into rounded corners and a wide, gently curved bottom, rolling under.
    paintSmoothFoot(canvas,W,H-44,H,14,16,8,Rgb{70,73,84},0.45f);

    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(deviceNavigatorButton(profile,button))continue;
        const bool held=down(button.key);
        const SDL_Rect pocket=shifted(button.bounds);
        const float corner=deviceButtonCorner(profile,pocket);
        const float x0=pocket.x-2,y0=pocket.y-2,x1=pocket.x+pocket.w+2,y1=pocket.y+pocket.h+2;
        // Recessed pocket with a thin grey rim, lit along its lower lip.
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(pocket,corner,x,y));},
                     [&](float,float y,Rgb) {return mix(Rgb{3,3,5},Rgb{11,12,16},clamp01((y-pocket.y)/pocket.h));});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(deviceRoundedDistance(pocket,corner,x,y))-0.45f);
        },[&](float,float y,Rgb) {return mix(Rgb{40,42,50},Rgb{86,90,102},clamp01((y-pocket.y)/pocket.h));});
        // Black domed key; holding it presses it into the pocket.
        const float sink=held ? 0.8f : 0;
        SDL_Rect key{pocket.x+3,pocket.y+3,pocket.w-6,pocket.h-6};
        const float kcorner=corner-2.5f,kcx=key.x+key.w*0.5f,kcy=key.y+key.h*0.5f+sink;
        auto keyDistance=[&](float x,float y) {return deviceRoundedDistance(key,kcorner,x,y-sink);};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(keyDistance(x,y-1.2f))*(held?0.3f:0.7f);},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(keyDistance(x,y));},
                     [&](float x,float y,Rgb) {
            const float r=std::hypot((x-kcx)/(key.w*0.5f),(y-kcy+key.h*0.3f)/(key.h*0.6f));
            Rgb c=Rgb{30,31,37}+Rgb{30,32,37}*std::pow(clamp01(1-r),2.f);
            c=mix(Rgb{9,10,13},c,clamp01(-keyDistance(x,y)/3.5f));
            // Held: darker, with an inner shadow under the pocket's top lip.
            return held ? c*(0.4f+0.25f*clamp01(-keyDistance(x,y-1.5f)/3)) : c;
        });
        // Thin lit edge around the key, strongest along the top.
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(keyDistance(x,y)+0.8f)-0.35f)*(held?0.15f:0.25f+0.35f*clamp01((kcy-y)/(key.h*0.5f)));
        },[](float,float,Rgb) {return Rgb{80,84,94};});
        const Rgb ink=held ? Rgb{84,88,98} : Rgb{176,180,188};
        canvas.paint(kcx-10,kcy-10,kcx+10,kcy+10,[&](float x,float y) {
            return canvas.edge(iconDistance(button.icon,(x-kcx)/0.92f,(y-kcy)/0.92f)*0.92f-0.55f);
        },[&](float,float,Rgb) {return ink;});
    }

    // Five-way: a bright chrome bevel round a gunmetal face, then a dark groove round a
    // gunmetal select key with a lit rim.
    if(profile.navigator.w>0)
        paintNavigator(canvas,profile,ox,pressed,{Rgb{4,5,7},Rgb{222,225,231},Rgb{122,126,134},Rgb{96,99,106},
                                                  Rgb{70,73,80},Rgb{255,255,255},4,0.75f,0.3f,0.6f,
                                                  Rgb{8,9,12},Rgb{116,119,126},Rgb{70,72,79},Rgb{214,218,226}});
}

SDL_Texture* canvasTexture(SDL_Renderer* renderer, const Canvas& canvas) {
    auto* surface=SDL_CreateRGBSurfaceWithFormat(0,canvas.w,canvas.h,32,SDL_PIXELFORMAT_RGBA32);
    if(!surface)return nullptr;
    for(int y=0;y<canvas.h;++y) {
        auto* row=static_cast<Uint8*>(surface->pixels)+y*surface->pitch;
        for(int x=0;x<canvas.w;++x) {
            const auto& p=canvas.pixels[size_t(y)*canvas.w+x];
            row[x*4]=Uint8(std::lround(std::min(255.f,std::max(0.f,p.r))));
            row[x*4+1]=Uint8(std::lround(std::min(255.f,std::max(0.f,p.g))));
            row[x*4+2]=Uint8(std::lround(std::min(255.f,std::max(0.f,p.b))));
            row[x*4+3]=255;
        }
    }
    auto* texture=SDL_CreateTextureFromSurface(renderer,surface);
    if(texture)SDL_SetTextureBlendMode(texture,SDL_BLENDMODE_NONE);
    SDL_FreeSurface(surface);
    return texture;
}

// Stroke capitals and digits for the keyboard labels: x from the glyph centre, y from the
// baseline, 7 units high.
float glyphDistance(char c, float x, float y) {
    float d=1e9f;
    auto line=[&](float ax,float ay,float bx,float by) {d=std::min(d,segment(x,y,ax,ay,bx,by));};
    switch(c) {
        case 'A': line(-2.6f,0,0,-7);line(0,-7,2.6f,0);line(-1.6f,-2.4f,1.6f,-2.4f);break;
        case 'B':
            line(-2.2f,0,-2.2f,-7);line(-2.2f,-7,0.2f,-7);line(-2.2f,-3.6f,0.6f,-3.6f);line(-2.2f,0,0.6f,0);
            d=std::min({d,arc(x,y,0.2f,-5.3f,1.7f,degrees(-90),degrees(90)),arc(x,y,0.6f,-1.8f,1.8f,degrees(-90),degrees(90))});
            break;
        case 'C': d=arc(x,y,0.3f,-3.5f,3.5f,degrees(45),degrees(315));break;
        case 'D':
            line(-2.2f,0,-2.2f,-7);line(-2.2f,-7,-0.6f,-7);line(-2.2f,0,-0.6f,0);
            d=std::min(d,arc(x,y,-0.6f,-3.5f,3.5f,degrees(-90),degrees(90)));
            break;
        case 'E': line(-2.2f,0,-2.2f,-7);line(-2.2f,-7,2.2f,-7);line(-2.2f,-3.6f,1.6f,-3.6f);line(-2.2f,0,2.2f,0);break;
        case 'F': line(-2.2f,0,-2.2f,-7);line(-2.2f,-7,2.2f,-7);line(-2.2f,-3.6f,1.6f,-3.6f);break;
        case 'I': line(0,0,0,-7);break;
        case 'L': line(-2,0,-2,-7);line(-2,0,2.2f,0);break;
        case 'M': line(-2.8f,0,-2.8f,-7);line(-2.8f,-7,0,-2.4f);line(0,-2.4f,2.8f,-7);line(2.8f,-7,2.8f,0);break;
        case 'N': line(-2.4f,0,-2.4f,-7);line(-2.4f,-7,2.4f,0);line(2.4f,0,2.4f,-7);break;
        case 'O': d=std::fabs(std::hypot(x/2.9f,(y+3.5f)/3.5f)-1)*2.9f;break;
        case 'P':
            line(-2.2f,0,-2.2f,-7);line(-2.2f,-7,0.2f,-7);line(-2.2f,-3.4f,0.2f,-3.4f);
            d=std::min(d,arc(x,y,0.2f,-5.2f,1.8f,degrees(-90),degrees(90)));
            break;
        case 'R':
            line(-2.2f,0,-2.2f,-7);line(-2.2f,-7,0.2f,-7);line(-2.2f,-3.4f,0.2f,-3.4f);line(-0.2f,-3.4f,2.4f,0);
            d=std::min(d,arc(x,y,0.2f,-5.2f,1.8f,degrees(-90),degrees(90)));
            break;
        case 'S':
            d=std::min(arc(x,y,0,-5.25f,1.75f,degrees(90),degrees(330)),arc(x,y,0,-1.75f,1.75f,degrees(270),degrees(510)));
            break;
        case 'T': line(-2.6f,-7,2.6f,-7);line(0,-7,0,0);break;
        case 'U': line(-2.4f,-7,-2.4f,-2.4f);line(2.4f,-7,2.4f,-2.4f);d=std::min(d,arc(x,y,0,-2.4f,2.4f,degrees(0),degrees(180)));break;
        case 'a': d=ring(x,y,-0.4f,-2.5f,2.5f);line(2.1f,-5.2f,2.1f,0);break;
        case 'b': d=ring(x,y,0.4f,-2.5f,2.5f);line(-2.1f,-7.4f,-2.1f,0);break;
        case 'c': d=arc(x,y,0.3f,-2.5f,2.5f,degrees(45),degrees(315));break;
        case '1': line(0.4f,-7,0.4f,0);line(-1.6f,-5.4f,0.4f,-7);break;
        case '2': {
            const float cx=0,cy=-5,r=2;
            d=arc(x,y,cx,cy,r,degrees(180),degrees(390));
            line(cx+r*std::cos(degrees(30)),cy+r*std::sin(degrees(30)),-2.2f,0);line(-2.2f,0,2.4f,0);
            break;
        }
        case '3':
            d=std::min(arc(x,y,0,-5.2f,1.8f,degrees(200),degrees(450)),arc(x,y,0,-1.8f,1.9f,degrees(270),degrees(520)));
            break;
        default: break;
    }
    return d;
}
float textDistance(const char* text, float x, float y) {
    const float advance=6.2f;
    const size_t n=std::strlen(text);
    float d=1e9f;
    for(size_t i=0;i<n;++i)d=std::min(d,glyphDistance(text[i],x-(i-(n-1)*0.5f)*advance,y));
    return d;
}

void paintE2Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[&](float,float) {return 1.f;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // Original vector artwork: brushed silver face under the silkscreen glass, a fine groove
    // across at 14 that rises round the five-way's housing, and a curved chin.
    const float step=14;
    canvas.paint(0,0,W,H,all,[&](float x,float y,Rgb) {
        Rgb c=y<step ? mix(Rgb{196,199,204},Rgb{186,189,194},y/step)
                     : mix(Rgb{180,184,190},Rgb{138,142,149},std::pow((y-step)/(H-step),1.3f));
        if(y>=step)c=c+Rgb{12,12,12}*std::exp(-std::pow((y-step-3)/4,2.f));
        c=c+Rgb{3,3,3}*std::sin(y*9.1f+std::sin(x*0.37f)*0.6f);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.14f*t*t);
    });
    // Lower edge of the silkscreen glass's dark frame, then its chamfer.
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.8f);},[](float,float,Rgb) {return Rgb{38,40,44};});
    canvas.paint(0,0,W,5,[&](float,float y) {return canvas.edge(std::fabs(y-2.6f)-0.45f)*0.85f;},
                 [](float,float,Rgb) {return Rgb{240,242,245};});
    SDL_Rect housing{0,0,0,0};
    if(profile.navigator.w>0) {
        housing=shifted(profile.navigator);
        housing.x-=4;housing.y-=3;housing.w+=8;housing.h+=7;
    }
    const float hc=profile.navigatorCorner+4;
    auto dh=[&](float x,float y) {return housing.w>0 ? deviceRoundedDistance(housing,hc,x,y) : 1e9f;};
    // The groove: dark over a lit lower edge, stopping at the housing, which it follows round.
    canvas.paint(0,step-2,W,step+3,[&](float x,float y) {return canvas.edge(std::fabs(y-step+0.3f)-0.45f)*0.75f*clamp01(dh(x,y)-1);},
                 [](float,float,Rgb) {return Rgb{92,96,104};});
    canvas.paint(0,step-1,W,step+3,[&](float x,float y) {return canvas.edge(std::fabs(y-step-0.9f)-0.4f)*0.8f*clamp01(dh(x,y)-1);},
                 [](float,float,Rgb) {return Rgb{244,246,249};});
    if(housing.w>0) {
        canvas.paint(housing.x-2,housing.y-2,housing.x+housing.w+2,housing.y+housing.h+3,[&](float x,float y) {
            return canvas.edge(std::fabs(dh(x,y))-0.45f)*0.75f*clamp01((step+12-y)/12);
        },[](float,float,Rgb) {return Rgb{92,96,104};});
        canvas.paint(housing.x-2,housing.y-2,housing.x+housing.w+2,housing.y+housing.h+3,[&](float x,float y) {
            return canvas.edge(std::fabs(dh(x,y)-0.9f)-0.4f)*0.8f;
        },[](float,float,Rgb) {return Rgb{244,246,249};});
    }
    // The sides run straight down into rounded corners and a gently curved bottom, rolling under.
    paintSmoothFoot(canvas,W,H-46,H,16,18,8,Rgb{226,228,232},0.4f);

    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(deviceNavigatorButton(profile,button))continue;
        const bool held=down(button.key);
        const SDL_Rect key=shifted(button.bounds);
        const float corner=deviceButtonCorner(profile,key),sink=held ? 0.7f : 0;
        const float x0=key.x-4,y0=key.y-4,x1=key.x+key.w+4,y1=key.y+key.h+6;
        const float kcx=key.x+key.w*0.5f,kcy=key.y+key.h*0.5f+sink;
        auto d=[&](float x,float y) {return deviceRoundedDistance(key,corner,x,y);};
        // Soft shadow and a dark seam round the key.
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2-d(x,y-1.4f))/4)*(held?0.15f:0.3f);},
                     [](float,float,Rgb) {return Rgb{30,32,36};});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)-1.1f);},
                     [](float,float,Rgb) {return Rgb{62,65,71};});
        // Bright silver rim, lit along the top, round a light face.
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float,float y,Rgb) {
            const Rgb c=mix(Rgb{248,249,251},Rgb{160,164,170},clamp01((y-key.y)/key.h));
            return held ? c*0.82f : c;
        });
        auto face=[&](float x,float y) {return d(x,y-sink)+1.8f;};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-key.y-sink)/key.h);
            Rgb c=mix(Rgb{204,207,212},Rgb{170,174,180},t);
            const float r=std::hypot((x-kcx)/(key.w*0.45f),(y-key.y-sink-key.h*0.7f)/(key.h*0.35f));
            c=c+Rgb{14,14,15}*std::pow(clamp01(1-r),2.f);
            c=mix(Rgb{130,134,140},c,clamp01(-face(x,y)/2));
            // Held: darker, with a shadow under the rim's top edge.
            return held ? c*(0.66f+0.12f*clamp01(-face(x,y-1.5f)/3)) : c;
        });
        const Rgb ink=held ? Rgb{36,39,44} : Rgb{44,47,53};
        canvas.paint(kcx-11,kcy-11,kcx+11,kcy+11,[&](float x,float y) {
            return canvas.edge(iconDistance(button.icon,(x-kcx)/1.05f,(y-kcy)/1.05f)*1.05f-0.7f);
        },[&](float,float,Rgb) {return ink;});
    }

    // Polished silver five-way with a light silver select key in a dark groove.
    if(profile.navigator.w>0)
        paintNavigator(canvas,profile,ox,pressed,{Rgb{70,73,79},Rgb{248,249,251},Rgb{150,154,161},Rgb{160,164,171},
                                                  Rgb{236,238,241},Rgb{255,255,255},6,0.35f,0.14f,0.7f,
                                                  Rgb{58,61,68},Rgb{232,234,238},Rgb{174,178,184},Rgb{255,255,255}});
}

// Colours of a light silver key sitting in a dark outline groove.
struct SilverKeyLook {
    Rgb groove, faceTop, faceBottom, sheen, lip, ink, inkHeld;
    float grooveWidth, held;
    // How much the face darkens from its centre to its edge, for a domed cap; 0 for flat.
    float dome{0};
};

// A raised silver key of any shape: a dark groove round it, a bright lip on the body below the
// groove, a lit face and its icon. Held keys sink and darken. d is the key's signed distance,
// negative inside; key is its bounding rectangle.
template <class Distance>
void paintSilverKeyShape(Canvas& canvas, const SDL_Rect& key, Distance d, bool held, DeviceControlIcon icon,
                         float iconScale, const SilverKeyLook& look, bool drawIcon=true, float inset=0) {
    const float sink=held ? 0.7f : 0,gw=look.grooveWidth;
    const float x0=key.x-gw-4,y0=key.y-gw-4,x1=key.x+key.w+gw+4,y1=key.y+key.h+gw+6;
    const float kcx=key.x+key.w*0.5f,kcy=key.y+key.h*0.5f+sink;
    // Bright lip where the body curves into the groove, strongest underneath.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)-gw-0.6f)-0.6f)*clamp01(0.15f+0.85f*(y-key.y)/key.h);
    },[&](float,float,Rgb) {return look.lip;});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)-gw);},
                 [&](float,float,Rgb) {return look.groove;});
    // Face: lit along the top, a soft sheen across its middle, darkening into the groove.
    auto face=[&](float x,float y) {return d(x,y-sink);};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y)+0.3f);},[&](float x,float y,Rgb) {
        const float t=clamp01((y-key.y-sink)/key.h);
        Rgb c=mix(look.faceTop,look.faceBottom,t);
        const float r=std::hypot((x-kcx)/(key.w*0.5f),(y-key.y-sink-key.h*0.35f)/(key.h*0.45f));
        c=c+look.sheen*std::pow(clamp01(1-r),1.5f);
        if(look.dome>0) {
            // Lit from above: brightest a little over the centre, falling off towards the edges.
            const float rx=(x-kcx)/(key.w*0.5f-inset),ry=(y-kcy+key.h*0.12f)/(key.h*0.5f-inset);
            c=c*(1+look.dome*(0.3f-clamp01(rx*rx*0.6f+ry*ry)));
        }
        c=mix(c*0.72f,c,clamp01(-face(x,y)/2.2f));
        // Held: darker, with a shadow under the groove's top edge.
        return held ? c*(look.held+0.12f*clamp01(-face(x,y-1.6f)/3)) : c;
    });
    // Fine highlight just inside the top edge.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(face(x,y)+1.1f)-0.35f)*(held?0.15f:0.6f)*clamp01((kcy-y)/(key.h*0.5f));
    },[](float,float,Rgb) {return Rgb{252,253,255};});
    if(!drawIcon)return;
    const Rgb ink=held ? look.inkHeld : look.ink;
    const float reach=11*iconScale;
    canvas.paint(kcx-reach,kcy-reach,kcx+reach,kcy+reach,[&](float x,float y) {
        return canvas.edge(iconDistance(icon,(x-kcx)/iconScale,(y-kcy)/iconScale)*iconScale-0.65f*iconScale);
    },[&](float,float,Rgb) {return ink;});
}
// A raised silver key of any rounded rectangle; inset draws it that many units inside its
// rectangle on every side.
void paintSilverKey(Canvas& canvas, const SDL_Rect& key, float corner, bool held, DeviceControlIcon icon,
                    float iconScale, const SilverKeyLook& look, bool drawIcon=true, float inset=0) {
    paintSilverKeyShape(canvas,key,[&](float x,float y) {return deviceRoundedDistance(key,corner,x,y)+inset;},held,icon,
                        iconScale,look,drawIcon,inset);
}

// Original Zire 72 body: satin silver with a blue cast.
const Rgb zire72Body{148,152,166};

void paintZire72Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[&](float,float) {return 1.f;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // One satin body colour from the silkscreen glass down, lit a little from above, its lower
    // edge rolling under along a gentle curve.
    canvas.paint(0,0,W,H,all,[&](float x,float y,Rgb) {
        Rgb c=mix(zire72Body*1.04f,zire72Body*0.88f,std::pow(y/H,1.2f));
        c=c+Rgb{2.5f,2.5f,2.5f}*std::sin(y*8.3f+std::sin(x*0.29f)*0.7f);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.16f*t*t);
    });
    // The silkscreen glass's dark lower edge.
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1);},[](float,float,Rgb) {return Rgb{40,43,50};});
    paintSmoothFoot(canvas,W,H-30,H,6,12,5,Rgb{230,234,242},0.35f);

    const SilverKeyLook keys{Rgb{30,33,42},Rgb{222,226,234},Rgb{176,181,192},Rgb{12,12,13},Rgb{230,234,242},
                             Rgb{44,47,56},Rgb{36,38,46},1.7f,0.72f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(deviceNavigatorButton(profile,button))continue;
        const SDL_Rect key=shifted(button.bounds);
        paintSilverKey(canvas,key,deviceButtonCorner(profile,key),down(button.key),button.icon,1.0f,keys);
    }

    // Silver rounded-square five-way: a raised outer rim falling inwards to a light
    // rounded-rectangle select key.
    if(profile.navigator.w>0)
        paintNavigator(canvas,profile,ox,pressed,{Rgb{30,33,42},Rgb{242,245,250},Rgb{164,171,186},Rgb{124,131,146},
                                                  Rgb{190,196,208},Rgb{255,255,255},8,0.45f,0.3f,0.72f,
                                                  Rgb{34,37,46},Rgb{218,222,230},Rgb{168,173,184},Rgb{250,251,253}});
    // A dark step where the rim drops to the inner face.
    if(profile.navigator.w>0) {
        SDL_Rect nav=profile.navigator;nav.x+=ox;
        const float inner=profile.navigatorCorner-8;
        const SDL_Rect step{nav.x+8,nav.y+8,nav.w-16,nav.h-16};
        canvas.paint(nav.x,nav.y,nav.x+nav.w,nav.y+nav.h,[&](float x,float y) {
            return canvas.edge(std::fabs(deviceRoundedDistance(step,inner,x,y))-0.5f)*
                   (0.35f+0.4f*clamp01((nav.y+nav.h-y)/nav.h));
        },[](float,float,Rgb) {return Rgb{44,48,60};});
    }
}

// The m515's metal colour, whether its keys are black (silver otherwise), the width of the dark
// ring round each app key and the scroll housing's corner (0 for a pill).
struct M515Look {
    Rgb body;
    bool blackKeys;
    float ring;
    float housingCorner{0};
};
// m515: satin silver metal with a faint mauve tint. m500: graphite silver with a blue cast and
// black keys. WorkPad c500: black with black keys in a squarer housing. m505: a lighter, plain
// silver with thinner rings. m520: darker gunmetal.
const M515Look m515Look{Rgb{170,166,174},false,3.8f},m500Look{Rgb{142,147,160},true,3.8f},
               c500Look{Rgb{58,59,63},true,3.8f,10},m505Look{Rgb{180,181,184},false,3.f},
               m520Look{Rgb{136,138,144},false,3.8f};
// i705: pale silver with a green cast and dark grey keys in light rings, the scroll keys in a pill.
const M515Look i705Look{Rgb{184,190,180},true,3.f};

void paintM515Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       const M515Look& look515) {
    const Rgb body=look515.body;
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[&](float,float) {return 1.f;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // Satin silver metal, lit from above.
    canvas.paint(0,0,width,H,all,[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.04f,body*0.78f,std::pow(y/H,1.1f));
        c=c+Rgb{2,2,2}*std::sin(y*7.7f+std::sin(x*0.31f)*0.8f);
        const float t=std::fabs(x-width*0.5f)/(width*0.5f);
        return c*(1-0.22f*t*t);
    });
    // Lower edge of the silkscreen bezel.
    canvas.paint(0,0,width,4,[&](float,float y) {return canvas.edge(y-1.4f);},[](float,float,Rgb) {return Rgb{62,60,66};});
    canvas.paint(0,0,width,6,[&](float,float y) {return canvas.edge(std::fabs(y-2.6f)-1)*0.85f;},
                 [](float,float,Rgb) {return Rgb{226,224,230};});
    // The chin under the keys, its lower edge curving up a little to the rounded corners.
    auto outline=[&](float x,float y) {
        const float t=(x-width*0.5f)/(width*0.5f);
        return std::max(palmBox(width,H,26)(x,y),y-(H-12*t*t));
    };
    paintPalmFoot(canvas,width,H-40,H,outline,10,body*1.3f,0.3f);

    // Each key is a silver or black dome in a dark ring; the ring's outer edge is the hit area.
    const SilverKeyLook silver{Rgb{24,24,28},Rgb{224,222,228},Rgb{160,158,166},Rgb{18,18,18},Rgb{214,212,220},
                               Rgb{40,40,46},Rgb{30,30,36},look515.ring,0.7f};
    const SilverKeyLook black{Rgb{16,16,18},Rgb{78,78,84},Rgb{34,34,38},Rgb{12,12,13},Rgb{214,212,220},
                              Rgb{206,208,212},Rgb{130,132,136},look515.ring,0.6f};
    const SilverKeyLook& keys=look515.blackKeys ? black : silver;
    // The scroll keys sit in thinner rings.
    SilverKeyLook scroll=keys;
    scroll.grooveWidth=2.2f;scroll.groove=Rgb{52,51,58};
    auto paintRound=[&](const DeviceButton& button,bool icon) {
        const SDL_Rect hit=shifted(button.bounds);
        const auto& look=icon ? keys : scroll;
        const int g=int(look.grooveWidth+0.5f)+(icon ? 0 : 1);
        const SDL_Rect dome{hit.x+g,hit.y+g,hit.w-2*g,hit.h-2*g};
        paintSilverKey(canvas,dome,dome.w*0.5f,down(button.key),button.icon,1.2f,look,icon);
    };
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(button.key==keyIdUp || button.key==keyIdDown)continue;
        paintRound(button,true);
    }

    // Scroll keys: two plain domes stacked in a recessed pill housing.
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdDown)dn=&profile.buttons[i];
    }
    if(up && dn) {
        const SDL_Rect a=shifted(up->bounds),b=shifted(dn->bounds);
        const SDL_Rect housing{a.x-5,a.y-5,a.w+10,b.y+b.h-a.y+10};
        const float hr=look515.housingCorner>0 ? look515.housingCorner : housing.w*0.5f;
        auto dh=[&](float x,float y) {return deviceRoundedDistance(housing,hr,x,y);};
        const float x0=housing.x-4,y0=housing.y-3,x1=housing.x+housing.w+4,y1=housing.y+housing.h+4;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(dh(x,y)-1.2f)-0.6f)*clamp01(0.2f+0.8f*(y-housing.y)/housing.h);
        },[](float,float,Rgb) {return Rgb{222,220,228};});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dh(x,y));},[&](float,float y,Rgb) {
            const Rgb c=mix(Rgb{104,102,110},Rgb{146,144,152},clamp01((y-housing.y)/housing.h));
        return look515.blackKeys ? mix(c,body,0.5f)*0.8f : c;
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(dh(x,y))-0.5f)*0.7f;},
                     [](float,float,Rgb) {return Rgb{60,59,66};});
        paintRound(*up,false);
        paintRound(*dn,false);
    }
}

// The peanut-shaped IIIx scroll rocker: two round lobes joined by a narrower waist.
float iiixRocker(float x, float y, float cx, float top, float bottom, float grow) {
    const float r=15+grow,waist=8.5f+grow;
    const float a=std::hypot(x-cx,y-top)-r,b=std::hypot(x-cx,y-bottom)-r,c=segment(x,y,cx,top,cx,bottom)-waist;
    // Smooth union rounds the waist into the lobes.
    const float k=9,m=std::min(a,b),h=std::max(k-std::fabs(m-c),0.f)/k;
    return std::min(m,c)-h*h*k*0.25f;
}

// The IIIx and IIIc teal power key, with a small sun for the backlight.
void paintTealPower(Canvas& canvas, const DeviceControlProfile& profile, const DeviceButton* power, int ox,
                    DeviceKeyMask pressed) {
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const SDL_Rect r=shifted(power->bounds);
    const bool held=down(keyIdPower);
    const float corner=deviceButtonCorner(profile,*power),sink=held ? 0.8f : 0;
    auto dp=[&](float x,float y) {return deviceRoundedDistance(r,corner,x,y);};
    const float x0=r.x-3,y0=r.y-3,x1=r.x+r.w+3,y1=r.y+r.h+4;
    const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.38f+sink;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y)-1.2f);},[](float,float,Rgb) {return Rgb{16,17,16};});
    auto face=[&](float x,float y) {return dp(x,y-sink)+0.2f;};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-r.y-sink)/r.h);
        Rgb c=mix(Rgb{44,170,150},Rgb{22,118,104},t);
        c=c+Rgb{30,30,30}*std::pow(clamp01(1-std::fabs(x-cx+1.5f)/4),2.f)*(1-t);
        c=mix(c*0.7f,c,clamp01(-face(x,y)/1.6f));
        return held ? c*(0.6f+0.15f*clamp01(-face(x,y-1.5f)/3)) : c;
    });
    const Rgb ink=held ? Rgb{40,110,98} : Rgb{150,220,206};
    canvas.paint(cx-5,cy-5,cx+5,cy+5,[&](float x,float y) {
        float d=ring(x,y,cx,cy,1.5f)-0.5f;
        for(int n=0;n<8;++n) {
            const float c=std::cos(degrees(45*n)),sn=std::sin(degrees(45*n));
            d=std::min(d,segment(x,y,cx+2.9f*c,cy+2.9f*sn,cx+4*c,cy+4*sn)-0.4f);
        }
        return canvas.edge(d);
    },[&](float,float,Rgb) {return ink;});
}

// IIIx-family plastic and keys: the body, the ring round each app key (dark pocket or raised
// collar), the light catching rims, the key and rocker domes (base plus highlight), the groove
// round the rocker and the printed icons.
struct IIIxLook {
    Rgb body;
    Rgb pocketTop{24,26,25},pocketBottom{38,41,39},lip{104,109,105},rockerLip{100,105,101};
    Rgb key{50,54,52},keyLight{34,36,35},keyEdge{30,32,31},keyRim{116,121,117};
    Rgb rocker{54,58,56},rockerLight{36,38,37},rockerRim{120,125,121},groove{16,17,16},chevron{118,123,119};
    Rgb ink{196,200,194},inkHeld{110,114,110};
};
// Body plastic: IIIx dark charcoal, IIIe the same a hair warmer, IIIxe a faintly cooler slate.
const IIIxLook iiixLook{Rgb{60,64,61}},iiieLook{Rgb{67,64,57}},iiixeLook{Rgb{61,65,68}};
// Palm VII and VIIx: near-black charcoal. TRGpro: a warm dark taupe grey.
const IIIxLook palmVIILook{Rgb{44,46,47}},trgProLook{Rgb{82,78,72}};
// Palm III: lighter blue-grey plastic, the keys and rocker the body's grey in raised collars a
// shade darker, with white print.
const IIIxLook palmIIILook{Rgb{116,122,128},Rgb{70,75,79},Rgb{86,92,96},Rgb{150,156,160},Rgb{146,152,156},
                           Rgb{90,96,100},Rgb{44,46,47},Rgb{60,64,67},Rgb{164,170,174},
                           Rgb{94,100,104},Rgb{44,46,47},Rgb{166,172,176},Rgb{46,50,53},Rgb{156,162,166},
                           Rgb{232,236,236},Rgb{140,146,148}};

void paintIIIxControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       const IIIxLook& look) {
    const Rgb body=look.body;
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[&](float,float) {return 1.f;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // Textured plastic, lit from above, over the deep chin under the keys.
    canvas.paint(0,0,width,H,all,[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.08f,body*0.84f,std::pow(y/H,1.2f));
        c=c+Rgb{7,7,7}*speckle(x,y);
        const float t=std::fabs(x-width*0.5f)/(width*0.5f);
        return c*(1-0.16f*t*t);
    });
    // The lower edge of the screen window, then the rounded lip of the bezel.
    canvas.paint(0,0,width,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{18,19,18};});
    canvas.paint(0,0,width,9,[&](float,float y) {return canvas.edge(std::fabs(y-3.6f)-1.2f)*0.55f;},
                 [&](float,float,Rgb) {return look.lip;});
    // The face's raised rim along the bottom, then the body rolling under to its rounded corners.
    paintPalmFoot(canvas,width,H-30,H,palmBox(width,H,22),12,look.lip,0.2f);

    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(button.key==keyIdUp || button.key==keyIdDown || button.key==keyIdPower)continue;
        const bool held=down(button.key);
        // Dark oval pocket, the hit area, lit along its lower outer lip.
        const SDL_Rect pocket=shifted(button.bounds);
        const float corner=deviceButtonCorner(profile,button);
        auto dp=[&](float x,float y) {return deviceRoundedDistance(pocket,corner,x,y);};
        const float x0=pocket.x-3,y0=pocket.y-3,x1=pocket.x+pocket.w+3,y1=pocket.y+pocket.h+4;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(dp(x,y)-0.9f)-0.7f)*clamp01((y-pocket.y)/pocket.h-0.15f)*0.8f;
        },[&](float,float,Rgb) {return look.lip;});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y));},[&](float x,float y,Rgb) {
            return mix(look.pocketTop,look.pocketBottom,clamp01((y-pocket.y)/pocket.h))+Rgb{4,4,4}*speckle(x,y);
        });
        // Grey dome; holding it presses it into the pocket.
        const float sink=held ? 0.8f : 0;
        const SDL_Rect key{pocket.x+5,pocket.y+4,pocket.w-10,pocket.h-8};
        const float kcorner=std::min(key.w,key.h)*0.5f,kcx=key.x+key.w*0.5f,kcy=key.y+key.h*0.5f+sink;
        auto dk=[&](float x,float y) {return deviceRoundedDistance(key,kcorner,x,y-sink);};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dk(x,y-1.6f))*(held?0.3f:0.75f);},
                     [](float,float,Rgb) {return Rgb{8,9,8};});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dk(x,y));},[&](float x,float y,Rgb) {
            const float r=std::hypot((x-kcx+key.w*0.12f)/(key.w*0.5f),(y-kcy+key.h*0.22f)/(key.h*0.55f));
            Rgb c=look.key+look.keyLight*std::pow(clamp01(1-r),1.6f)+Rgb{3,3,3}*speckle(x,y);
            c=mix(look.keyEdge,c,clamp01(-dk(x,y)/3));
            // Held: darker, with a shadow under the pocket's top lip.
            return held ? c*(0.55f+0.2f*clamp01(-dk(x,y-1.8f)/3)) : c;
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(dk(x,y)+0.8f)-0.35f)*(held?0.1f:0.45f)*clamp01((kcy-y)/(key.h*0.5f));
        },[&](float,float,Rgb) {return look.keyRim;});
        const Rgb ink=held ? look.inkHeld : look.ink;
        const float k=1.5f,reach=11*k;
        canvas.paint(kcx-reach,kcy-reach,kcx+reach,kcy+reach,[&](float x,float y) {
            return canvas.edge(iconDistance(button.icon,(x-kcx)/k,(y-kcy)/k)*k-0.6f*k);
        },[&](float,float,Rgb) {return ink;});
    }

    // Scroll rocker: one peanut-shaped key in a matching groove, its top lobe rocking up and its
    // bottom lobe down.
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;const DeviceButton* power=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdDown)dn=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdPower)power=&profile.buttons[i];
    }
    if(up && dn) {
        const SDL_Rect a=shifted(up->bounds),b=shifted(dn->bounds);
        const float cx=a.x+a.w*0.5f,top=a.y+15.5f,bottom=b.y+b.h-15.5f,split=b.y;
        const bool upHeld=down(keyIdUp),dnHeld=down(keyIdDown);
        auto dr=[&](float x,float y,float grow) {return iiixRocker(x,y,cx,top,bottom,grow);};
        // How far a point belongs to the held lobe, blended across the waist.
        auto heldAt=[&](float y) {
            const float t=clamp01(0.5f+(y-split)/6);
            return (1-t)*float(upHeld)+t*float(dnHeld);
        };
        const float x0=cx-22,y0=a.y-2,x1=cx+22,y1=b.y+b.h+2;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(dr(x,y,1.2f))-0.6f)*clamp01((y-a.y)/(b.y+b.h-a.y))*0.7f;
        },[&](float,float,Rgb) {return look.rockerLip;});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dr(x,y,0.4f));},[&](float,float,Rgb) {return look.groove;});
        auto face=[&](float x,float y) {return dr(x,y-0.7f*heldAt(y),-1.4f);};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
            // Each lobe is domed with its own highlight; the waist dips.
            const float ly=y<split ? top : bottom;
            const float r=std::hypot((x-cx+3)/15,(y-ly+5)/15);
            Rgb c=look.rocker+look.rockerLight*std::pow(clamp01(1-r),1.6f)+Rgb{3,3,3}*speckle(x,y);
            c=c*(1-0.25f*std::exp(-std::pow((y-split)/5,2.f)));
            c=mix(look.keyEdge,c,clamp01(-face(x,y)/3));
            return c*(1-0.42f*heldAt(y));
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            const float ly=y<split ? top : bottom;
            return canvas.edge(std::fabs(face(x,y)+0.8f)-0.35f)*0.45f*clamp01((ly-y)/10)*(1-0.8f*heldAt(y));
        },[&](float,float,Rgb) {return look.rockerRim;});
        // Small moulded chevrons on the lobes.
        for(int i=0;i<2;++i) {
            const float dir=i ? 1 : -1,yy=(i ? bottom : top)+dir*6.5f+0.7f*float(i ? dnHeld : upHeld);
            canvas.paint(cx-5,yy-4,cx+5,yy+4,[&](float x,float y) {
                return canvas.edge(std::min(segment(x,y,cx-2.6f,yy-dir*1.3f,cx,yy+dir*1.3f),
                                            segment(x,y,cx+2.6f,yy-dir*1.3f,cx,yy+dir*1.3f))-0.5f)*0.6f;
            },[&](float,float,Rgb) {return look.chevron;});
        }
    }

    // Teal power key at the far left.
    if(power)paintTealPower(canvas,profile,power,ox,pressed);
}

// A face with keys sunk in recesses, lit from above: its colour, the light along the bezel
// chamfer and recess edges, the recess walls in shadow and lit, and the flake in the finish.
// edge is a body colour round the face's sides and bottom, edgeWidth units wide (none at 0);
// plainScroll leaves the dimples off the scroll keys.
struct RecessFaceLook {
    Rgb face, chamfer, chamferHighlight, chamferShadow, bezel, foot, rollover, wallDark, wallLit, lip;
    float flake, sheen;
    Rgb edge{};
    float edgeWidth{0};
    bool plainScroll{false};
};
// Palm m125: a blue-grey metallic plate with a fine flake in a black rubber body.
const RecessFaceLook m125Look{Rgb{148,155,168},Rgb{222,227,236},Rgb{252,253,255},Rgb{74,80,92},Rgb{34,37,43},
                              Rgb{40,43,50},Rgb{236,240,248},Rgb{58,63,74},Rgb{204,210,222},Rgb{244,247,252},7,12,
                              Rgb{36,37,41}};
// Palm m100: a charcoal plastic face with a faint texture in a near-black body; dimmer light on
// the recess edges; plain scroll keys.
const RecessFaceLook m100Look{Rgb{58,60,64},Rgb{112,116,122},Rgb{140,144,150},Rgb{30,31,34},Rgb{18,19,21},
                              Rgb{22,23,25},Rgb{118,122,128},Rgb{20,21,24},Rgb{92,96,102},Rgb{132,136,142},6,5,
                              Rgb{36,37,40},0,true};
// Palm m130: a pale, nearly white silver plate in a blue body.
const RecessFaceLook m130Look{Rgb{208,212,218},Rgb{236,239,244},Rgb{253,254,255},Rgb{110,116,128},Rgb{34,38,46},
                              Rgb{42,46,56},Rgb{246,248,252},Rgb{84,90,102},Rgb{222,226,234},Rgb{250,251,254},5,10,
                              Rgb{62,106,152}};
// Palm m105: the m100's plastic a step lighter.
const RecessFaceLook m105Look{Rgb{72,74,79},Rgb{126,130,136},Rgb{152,156,162},Rgb{36,37,40},Rgb{18,19,21},
                              Rgb{26,27,30},Rgb{130,134,140},Rgb{24,25,28},Rgb{104,108,114},Rgb{144,148,154},6,5,
                              Rgb{48,50,54},0,true};
// Palm V: darker, warmer pewter. Vx: lighter, neutral silver.
const RecessFaceLook vLook{Rgb{124,118,111},Rgb{196,190,182},Rgb{236,232,226},Rgb{70,66,62},Rgb{36,34,32},
                           Rgb{50,47,44},Rgb{214,208,200},Rgb{54,51,48},Rgb{180,174,166},Rgb{226,221,214},4,9};
const RecessFaceLook vxLook{Rgb{174,177,182},Rgb{226,228,232},Rgb{252,253,255},Rgb{92,94,100},Rgb{40,42,46},
                           Rgb{60,62,66},Rgb{240,242,246},Rgb{70,72,78},Rgb{214,216,222},Rgb{248,249,252},4,10};

// A recess in a face of any shape d (negative inside), from top to bottom: its upper wall in
// shadow, its lower wall lit, a bright lip along the bottom edge.
template <class Distance>
void paintRecess(Canvas& canvas, const RecessFaceLook& look, float x0, float y0, float x1, float y1, float top,
                 float bottom, Distance d) {
    // The face rolling over into the recess catches light along the top.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)-0.6f)-0.5f)*0.55f*clamp01(1-(y-top)/(bottom-top)*1.6f);
    },[&](float,float,Rgb) {return look.rollover;});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-top)/(bottom-top)),lit=t*t*(3-2*t);
        Rgb c=mix(look.wallDark,look.wallLit,clamp01((lit-0.25f)/0.65f));
        // The wall darkens down towards the floor.
        c=c*(1-0.3f*clamp01(-d(x,y)/7));
        return c+Rgb{5,5,6}*speckle(x,y);
    });
    // A bright lip along the lower edge where the wall meets the face.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)+0.9f)-0.45f)*clamp01(((y-top)/(bottom-top)-0.55f)*2.6f);
    },[&](float,float,Rgb) {return look.lip;});
}

// A black matte key of shape d at rest (negative inside), in a recess: a dark gap round it, a
// domed face lit from the upper left and a fine edge highlight along the top. Held keys sink and
// darken. Returns nothing; icons go on top.
template <class Distance>
void paintBlackKey(Canvas& canvas, const SDL_Rect& key, bool held, Distance d) {
    const float sink=held ? 0.8f : 0;
    const float x0=key.x-3,y0=key.y-3,x1=key.x+key.w+3,y1=key.y+key.h+4;
    const float kcx=key.x+key.w*0.5f,kcy=key.y+key.h*0.5f+sink;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)-1.5f);},
                 [](float,float,Rgb) {return Rgb{12,13,15};});
    auto face=[&](float x,float y) {return d(x,y-sink);};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        const float r=std::hypot((x-kcx+key.w*0.12f)/(key.w*0.55f),(y-kcy+key.h*0.24f)/(key.h*0.6f));
        Rgb c=Rgb{36,37,40}+Rgb{36,37,41}*std::pow(clamp01(1-r),1.7f)+Rgb{3,3,3}*speckle(x,y);
        c=mix(Rgb{18,19,21},c,clamp01(-face(x,y)/3.2f));
        // Held: darker, with a shadow under the recess's top edge.
        return held ? c*(0.55f+0.2f*clamp01(-face(x,y-1.8f)/3)) : c;
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(face(x,y)+0.8f)-0.35f)*(held?0.12f:0.5f)*clamp01((kcy-y)/(key.h*0.5f));
    },[](float,float,Rgb) {return Rgb{118,122,130};});
}

// Two round lobes joined by a narrower waist, for the m125 scroll well.
float m125Peanut(float x, float y, float cx, float top, float bottom, float r, float waist) {
    const float a=std::hypot(x-cx,y-top)-r,b=std::hypot(x-cx,y-bottom)-r,c=segment(x,y,cx,top,cx,bottom)-waist;
    // Smooth union rounds the waist into the lobes.
    const float k=10,m=std::min(a,b),h=std::max(k-std::fabs(m-c),0.f)/k;
    return std::min(m,c)-h*h*k*0.25f;
}

// App keys: a rounded pocket, the hit area, with a black key inset units in and a light icon
// scaled by k.
void paintRecessedAppKeys(Canvas& canvas, const DeviceControlProfile& profile, int ox, DeviceKeyMask pressed,
                          const RecessFaceLook& look, int inset=6, float k=1.22f) {
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(button.key==keyIdUp || button.key==keyIdDown)continue;
        const bool held=(pressed&deviceKeyBit(button.key))!=0;
        SDL_Rect pocket=button.bounds;pocket.x+=ox;
        const float pr=deviceButtonCorner(profile,button);
        auto dp=[&](float x,float y) {return deviceRoundedDistance(pocket,pr,x,y);};
        paintRecess(canvas,look,pocket.x-3,pocket.y-3,pocket.x+pocket.w+3,pocket.y+pocket.h+3,
                    float(pocket.y),float(pocket.y+pocket.h),dp);
        const SDL_Rect key{pocket.x+inset,pocket.y+inset,pocket.w-2*inset,pocket.h-2*inset};
        const float kr=std::min(key.w,key.h)*0.5f;
        paintBlackKey(canvas,key,held,[&](float x,float y) {return deviceRoundedDistance(key,kr,x,y);});
        const float kcx=key.x+key.w*0.5f,kcy=key.y+key.h*0.5f+(held ? 0.8f : 0);
        const Rgb ink=held ? Rgb{112,116,122} : Rgb{204,208,214};
        const float reach=11*k;
        canvas.paint(kcx-reach,kcy-reach,kcx+reach,kcy+reach,[&](float x,float y) {
            return canvas.edge(iconDistance(button.icon,(x-kcx)/k,(y-kcy)/k)*k-0.6f*k);
        },[&](float,float,Rgb) {return ink;});
    }
}

// The face under the silkscreen window: lit from above, darker to the bottom and the sides, then
// the window's lower edge and the bright chamfer of the face.
void paintRecessFace(Canvas& canvas, const RecessFaceLook& look, int width, float H) {
    canvas.paint(0,0,width,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(look.face*1.08f,look.face*0.7f,std::pow(y/H,1.2f));
        c=c+Rgb{1,1,1.05f}*look.sheen*std::exp(-std::pow((y-10)/6,2.f));
        c=c+Rgb{1,1,1.1f}*look.flake*speckle(x,y);
        const float t=std::fabs(x-width*0.5f)/(width*0.5f);
        return c*(1-0.2f*t*t);
    });
    canvas.paint(0,0,width,3,[&](float,float y) {return canvas.edge(y-1.2f);},[&](float,float,Rgb) {return look.bezel;});
    canvas.paint(0,0,width,8,[&](float,float y) {return canvas.edge(std::fabs(y-3.4f)-1.8f)*0.85f;},
                 [&](float,float,Rgb) {return look.chamfer;});
    canvas.paint(0,0,width,8,[&](float,float y) {return canvas.edge(std::fabs(y-2.1f)-0.5f)*0.85f;},
                 [&](float,float,Rgb) {return look.chamferHighlight;});
    canvas.paint(0,4,width,9,[&](float,float y) {return canvas.edge(std::fabs(y-5.9f)-0.5f)*0.3f;},
                 [&](float,float,Rgb) {return look.chamferShadow;});
    canvas.paint(0,H-3,width,H,[&](float,float y) {return canvas.edge(std::fabs(y-H+0.8f)-0.8f)*0.5f;},
                 [&](float,float,Rgb) {return look.foot;});
    if(look.edgeWidth<=0)return;
    // The body round the face: the face's rounded outline, then the body colour outside it, lit
    // along the face's rim.
    const float e=look.edgeWidth;
    const SDL_Rect face{int(e),-40,int(width-2*e),int(H+40-e)};
    auto d=[&](float x,float y) {return deviceRoundedDistance(face,18,x,y);};
    canvas.paint(0,0,width,H,[&](float x,float y) {return canvas.edge(-d(x,y));},[&](float x,float y,Rgb) {
        return mix(look.edge*1.15f,look.edge*0.7f,clamp01(d(x,y)/e))+Rgb{3,3,4}*speckle(x,y);
    });
    canvas.paint(0,0,width,H,[&](float x,float y) {return canvas.edge(std::fabs(d(x,y)-0.5f)-0.5f)*0.7f;},
                 [&](float,float,Rgb) {return look.chamferHighlight;});
}

// The m100 family's body in 250 strip units to the LCD's width: the face plate, its lower edge
// one wide curve, sits in the body (look.edge), which rounds off under it into a tall chin. The
// silkscreen window's surround is a thin step down onto the plate.
void paintM1xxBody(Canvas& canvas, const RecessFaceLook& look, float W, float H) {
    const float cx=W*0.5f;
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    auto shell=[&](float x,float y) {
        const float dx=x-cx,dy=y-(H-101);
        return dy<0 ? std::fabs(dx)-191 : palmEllipse(dx,dy,191,101);
    };
    auto plate=[&](float x,float y) {
        const float dx=x-cx,dy=y-34;
        return dy<0 ? std::fabs(dx)-162 : palmEllipse(dx,dy,162,H-49);
    };
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(shell(x,y));},[&](float x,float y,Rgb) {
        return mix(look.edge*1.25f,look.edge*0.8f,clamp01(y/H))+Rgb{3,3,4}*speckle(x,y);
    });
    paintPalmFoot(canvas,W,H-60,H,shell,9,look.edge*2.2f,0.4f);
    // The plate's shadow on the body, then the plate.
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(plate(x,y-2.5f)-1)*0.5f;},
                 [](float,float,Rgb) {return Rgb{8,8,10};});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(plate(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(look.face*1.08f,look.face*0.74f,std::pow(clamp01(y/(H-10)),1.3f));
        c=c+Rgb{1,1,1.05f}*look.sheen*std::exp(-std::pow((y-16)/12,2.f));
        c=c+Rgb{1,1,1.1f}*look.flake*speckle(x,y);
        const float t=std::fabs(x-cx)/cx;
        return c*(1-0.16f*t*t);
    });
    // The plate's edge rolls away from the light: lit along the top of the curve, dark under it.
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(std::fabs(plate(x,y)+1.2f)-0.6f)*0.7f;},
                 [&](float,float,Rgb) {return look.chamferHighlight;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(std::fabs(plate(x,y)+3)-1.1f)*0.35f;},
                 [&](float,float,Rgb) {return look.chamferShadow;});
    // The window's surround, a thin step lower than the plate, with a bright chamfer round its foot.
    const SDL_Rect step{int(cx-140),-40,280,47};
    auto ds=[&](float x,float y) {return deviceRoundedDistance(step,10,x,y);};
    canvas.paint(0,0,W,9,[&](float x,float y) {return canvas.edge(ds(x,y));},[&](float,float,Rgb c) {return c*0.9f;});
    canvas.paint(0,0,W,11,[&](float x,float y) {return canvas.edge(std::fabs(ds(x,y)-0.8f)-0.7f)*0.8f;},
                 [&](float,float,Rgb) {return look.chamfer;});
    canvas.paint(0,0,W,11,[&](float x,float y) {return canvas.edge(std::fabs(ds(x,y)+1)-0.5f)*0.35f;},
                 [&](float,float,Rgb) {return look.chamferShadow;});
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.2f);},[&](float,float,Rgb) {return look.bezel;});
}

void paintM125Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       const RecessFaceLook& look) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    paintM1xxBody(canvas,look,width,H);

    paintRecessedAppKeys(canvas,profile,ox,pressed,look);

    // Scroll keys: two black keys, round at their outer ends and squarer where they meet, each
    // with a dimple, in one peanut-shaped well.
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdDown)dn=&profile.buttons[i];
    }
    if(!up || !dn)return;
    const SDL_Rect a=shifted(up->bounds),b=shifted(dn->bounds);
    const float cx=a.x+a.w*0.5f,lobe=a.w*0.5f,top=a.y+lobe,bottom=b.y+b.h-lobe;
    auto dw=[&](float x,float y) {return m125Peanut(x,y,cx,top,bottom,lobe+6,lobe);};
    const float wy0=a.y-6,wy1=b.y+b.h+6;
    paintRecess(canvas,look,cx-lobe-11,wy0-3,cx+lobe+11,wy1+3,wy0,wy1,dw);
    for(const auto* button:{up,dn}) {
        const SDL_Rect key=shifted(button->bounds);
        const bool held=down(button->key),isUp=button==up;
        // Round outer end, small corners at the inner end.
        const float outer=key.w*0.5f-0.5f,inner=5;
        auto dk=[&](float x,float y) {
            const bool upperHalf=y<key.y+key.h*0.5f;
            return deviceRoundedDistance(key,upperHalf==isUp ? outer : inner,x,y);
        };
        paintBlackKey(canvas,key,held,dk);
        if(look.plainScroll)continue;
        // A small dimple, shaded the other way from the key: dark at the top, lit at the bottom.
        const float sink=held ? 0.8f : 0,dcx=key.x+key.w*0.5f,dcy=key.y+key.h*0.5f+(isUp ? -1.5f : 1.5f)+sink;
        canvas.paint(dcx-6,dcy-6,dcx+6,dcy+6,[&](float x,float y) {return canvas.edge(std::hypot(x-dcx,y-dcy)-3.6f);},
                     [&](float,float y,Rgb) {
            const Rgb c=mix(Rgb{12,13,15},Rgb{46,48,53},clamp01((y-dcy+3.6f)/7.2f));
            return held ? c*0.7f : c;
        });
        canvas.paint(dcx-6,dcy-6,dcx+6,dcy+6,[&](float x,float y) {
            return canvas.edge(std::fabs(std::hypot(x-dcx,y-dcy)-3.4f)-0.35f)*(held?0.1f:0.4f)*clamp01((y-dcy)/3.6f);
        },[](float,float,Rgb) {return Rgb{110,114,122};});
    }
}

// The Palm V rocker: a tall rounded key pinched in at its waist, d negative inside.
float vRocker(float x, float y, const SDL_Rect& r, float corner, float pinch) {
    const float cy=r.y+r.h*0.5f;
    return deviceRoundedDistance(r,corner,x,y)+pinch*std::exp(-std::pow((y-cy)/(r.h*0.2f),2.f));
}

void paintVControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                    const RecessFaceLook& vLook) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    paintRecessFace(canvas,vLook,width,H);
    // The chin's lower edge curves up a little towards the sides and rounds into them.
    auto outline=[&](float x,float y) {
        const float t=(x-width*0.5f)/(width*0.5f);
        return std::max(palmBox(width,H,24)(x,y),y-(H-10*t*t));
    };
    paintPalmFoot(canvas,width,H-40,H,outline,10,vLook.rollover,0.3f);
    // Small oval keys in thin collars.
    paintRecessedAppKeys(canvas,profile,ox,pressed,vLook,3,1.1f);

    // Rocker: one narrow black pill in a matching recess, a little waisted, its upper half rocking
    // up and its lower half down, with a fine seam across the waist.
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdDown)dn=&profile.buttons[i];
    }
    if(!up || !dn)return;
    const SDL_Rect shape=shifted(up->shape),b=shifted(dn->bounds);
    const float corner=deviceButtonCorner(profile,*up),split=float(b.y);
    auto well=[&](float x,float y) {return vRocker(x,y,shape,corner,1.2f)-0.5f;};
    paintRecess(canvas,vLook,shape.x-4,shape.y-4,shape.x+shape.w+4,shape.y+shape.h+4,
                float(shape.y),float(shape.y+shape.h),well);
    const SDL_Rect key{shape.x+3,shape.y+3,shape.w-6,shape.h-6};
    for(int half=0;half<2;++half) {
        const SDL_Rect r=half ? SDL_Rect{key.x,int(split),key.w,key.y+key.h-int(split)} : SDL_Rect{key.x,key.y,key.w,int(split)-key.y};
        const bool held=down(half ? keyIdDown : keyIdUp);
        paintBlackKey(canvas,r,held,[&](float x,float y) {
            const float d=vRocker(x,y,key,corner-3,1.2f);
            return std::max(d,half ? split+0.4f-y : y-split+0.4f);
        });
    }
}

void paintIIIcControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // Dark navy textured plastic, lit from above, over the deep chin under the keys.
    const Rgb body{46,52,70};
    canvas.paint(0,0,width,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.1f,body*0.8f,std::pow(y/H,1.2f));
        c=c+Rgb{6,6,7}*speckle(x,y);
        const float t=std::fabs(x-width*0.5f)/(width*0.5f);
        return c*(1-0.16f*t*t);
    });
    canvas.paint(0,0,width,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{14,15,19};});
    canvas.paint(0,0,width,9,[&](float,float y) {return canvas.edge(std::fabs(y-3.6f)-1.2f)*0.5f;},
                 [](float,float,Rgb) {return Rgb{92,98,116};});
    paintPalmFoot(canvas,width,H-30,H,palmBox(width,H,22),12,Rgb{96,104,124},0.2f);

    // Dark oval keys, each in a matte dark grey collar.
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;const DeviceButton* power=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(button.key==keyIdUp)up=&button;
        if(button.key==keyIdDown)dn=&button;
        if(button.key==keyIdPower)power=&button;
        if(button.key==keyIdUp || button.key==keyIdDown || button.key==keyIdPower)continue;
        const bool held=down(button.key);
        const SDL_Rect pocket=shifted(button.bounds);
        const float pr=deviceButtonCorner(profile,button);
        auto dp=[&](float x,float y) {return deviceRoundedDistance(pocket,pr,x,y);};
        const float x0=pocket.x-3,y0=pocket.y-3,x1=pocket.x+pocket.w+3,y1=pocket.y+pocket.h+4;
        // The collar, a little lighter along the bottom, with a faint lit lip.
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y));},[&](float x,float y,Rgb) {
            return mix(Rgb{50,55,70},Rgb{68,74,92},clamp01((y-pocket.y)/pocket.h))+Rgb{4,4,5}*speckle(x,y);
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(dp(x,y)+0.6f)-0.4f)*0.5f*clamp01((y-pocket.y)/pocket.h-0.3f);
        },[](float,float,Rgb) {return Rgb{100,108,128};});
        const SDL_Rect key{pocket.x+5,pocket.y+5,pocket.w-10,pocket.h-10};
        const float kr=std::min(key.w,key.h)*0.5f;
        paintBlackKey(canvas,key,held,[&](float x,float y) {return deviceRoundedDistance(key,kr,x,y);});
        const float kcx=key.x+key.w*0.5f,kcy=key.y+key.h*0.5f+(held ? 0.8f : 0);
        const Rgb ink=held ? Rgb{108,114,124} : Rgb{198,204,214};
        const float k=1.3f,reach=11*k;
        canvas.paint(kcx-reach,kcy-reach,kcx+reach,kcy+reach,[&](float x,float y) {
            return canvas.edge(iconDistance(button.icon,(x-kcx)/k,(y-kcy)/k)*k-0.6f*k);
        },[&](float,float,Rgb) {return ink;});
    }

    // Scroll keys: two small separate oval pebbles, one over the other, each in a thin collar.
    if(up && dn) {
        for(const auto* button:{up,dn}) {
            const SDL_Rect key=shifted(button->bounds);
            const float kr=deviceButtonCorner(profile,*button);
            auto dk=[&](float x,float y) {return deviceRoundedDistance(key,kr,x,y);};
            canvas.paint(key.x-4,key.y-4,key.x+key.w+4,key.y+key.h+4,[&](float x,float y) {return canvas.edge(dk(x,y)-2.2f);},
                         [&](float x,float y,Rgb) {return Rgb{54,60,76}+Rgb{4,4,5}*speckle(x,y);});
            paintBlackKey(canvas,key,down(button->key),dk);
        }
    }
    if(power)paintTealPower(canvas,profile,power,ox,pressed);
}

// A Visor body colour, lit from above: the plastic, the shadowed upper wall of the key troughs, the
// lit lip along their lower edge, and the light where the chin rolls under; then the key caps'
// lit top and shadowed foot. The painted Platinum and Pro have caps in the body's own paint, the
// rest silver ones.
struct VisorLook { Rgb body, wallDark, lip, rim; float speck; Rgb capTop, capFoot; };
constexpr Rgb visorSilverTop{206,209,213},visorSilverFoot{140,143,149};
const VisorLook visorLooks[] = {
    {Rgb{58,61,68},Rgb{26,27,31},Rgb{104,108,118},Rgb{110,114,124},4,visorSilverTop,visorSilverFoot},     // graphite
    {Rgb{178,192,202},Rgb{116,128,138},Rgb{226,236,242},Rgb{232,240,246},3,visorSilverTop,visorSilverFoot}, // ice
    {Rgb{54,92,172},Rgb{26,46,98},Rgb{120,156,222},Rgb{132,166,228},3,visorSilverTop,visorSilverFoot},     // blue
    {Rgb{230,122,38},Rgb{150,66,16},Rgb{252,180,110},Rgb{255,190,124},3,visorSilverTop,visorSilverFoot},   // orange
    {Rgb{56,138,124},Rgb{24,74,66},Rgb{118,196,180},Rgb{128,204,188},3,visorSilverTop,visorSilverFoot},    // green
    {Rgb{158,162,170},Rgb{84,87,94},Rgb{204,208,216},Rgb{212,216,224},6,Rgb{192,195,201},Rgb{118,121,128}}, // platinum
    {Rgb{82,98,158},Rgb{38,48,90},Rgb{142,158,212},Rgb{150,166,220},6,visorSilverTop,visorSilverFoot},     // prism
    {Rgb{50,44,124},Rgb{20,16,60},Rgb{106,98,198},Rgb{114,106,208},3,visorSilverTop,visorSilverFoot},      // neo blue
    {Rgb{60,66,64},Rgb{24,27,26},Rgb{110,118,114},Rgb{118,126,122},3,visorSilverTop,visorSilverFoot},      // neo smoke
    {Rgb{170,32,42},Rgb{94,12,18},Rgb{228,98,102},Rgb{234,110,112},3,visorSilverTop,visorSilverFoot},      // neo red
    {Rgb{196,194,190},Rgb{126,124,120},Rgb{236,234,230},Rgb{240,238,234},5,Rgb{224,222,218},Rgb{150,148,144}}, // pro
};
const VisorLook& visorLook(DeviceControlStyle style) {
    const int i=int(style)-int(DeviceControlStyle::visorGraphite);
    return visorLooks[i];
}

// The Visor's app key marks, in strip units from the key centre: Date Book's page with a 1 and a
// second page behind it, To Do's sheet with a tick running out past its corner and Memo Pad's
// lined pad with its bound top. Address takes the shared handset.
float visorIconDistance(DeviceControlIcon icon, float x, float y) {
    float d=1e9f;
    auto line=[&](float ax,float ay,float bx,float by) {d=std::min(d,segment(x,y,ax,ay,bx,by));};
    switch(icon) {
        case DeviceControlIcon::calendar: {
            const float front=box(x,y,-4,-3,6.5f,7.5f);
            d=std::fabs(front);
            if(front>0.9f)d=std::min(d,std::fabs(box(x,y,-7,-6.5f,3.5f,4)));
            line(1.4f,-0.6f,1.4f,5);line(1.4f,-0.6f,-0.4f,1.2f);
            break;
        }
        case DeviceControlIcon::tasks: {
            const float sheet=box(x,y,-6,-4.5f,4.5f,7.5f);
            d=std::fabs(sheet);
            line(-3.6f,-0.6f,-1.4f,2);line(-1.4f,2,6.4f,-7);
            line(-3.4f,5,2.4f,5);
            break;
        }
        case DeviceControlIcon::memo: {
            d=std::fabs(box(x,y,-5.5f,-6,5.5f,7.5f));
            d=std::min(d,box(x,y,-5.5f,-7.4f,5.5f,-5)-0.2f);
            for(float row:{-2.2f,0.8f,3.8f})line(-3.2f,row,3.2f,row);
            break;
        }
        default: return iconDistance(icon,x,y);
    }
    return d;
}

// Handspring Visor: one colour of plastic over the whole strip, lit from above, its lower corners
// rolling under. The app keys sit in two shallow troughs joined round the scroll keys, each a
// silver dome in a dark gap ring; the scroll keys are half domes either side of a ridge of body.
void paintVisorControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                        const VisorLook& look) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(look.body*1.12f,look.body*0.84f,std::pow(y/H,1.1f));
        c=c+Rgb{1,1,1}*look.speck*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.12f*t*t);
    });
    // The glass's lower edge, then the light along the moulding under it.
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.4f);},[](float,float,Rgb) {return Rgb{14,15,17};});
    canvas.paint(0,0,W,8,[&](float,float y) {return canvas.edge(std::fabs(y-3.6f)-0.8f)*0.55f;},
                 [&](float,float,Rgb) {return look.rim;});
    // The body's sides roll away down the whole strip into its rounded lower corners.
    paintSmoothFoot(canvas,W,0,H,0,24,7,look.rim,0.35f);

    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;const DeviceButton* power=nullptr;
    std::vector<const DeviceButton*> apps;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key==keyIdUp)up=&b;
        else if(b.key==keyIdDown)dn=&b;
        else if(b.key==keyIdPower)power=&b;
        else apps.push_back(&b);
    }
    if(power) {
        // Power: a dark oval key whose centre sits a little inside the body's left edge (the
        // Prism's right), so its outer part runs off the edge, in a notch cut into the side.
        // Held, it sinks and darkens.
        const SDL_Rect r=shifted(power->bounds);
        const bool held=down(keyIdPower),right=r.x*2+r.w>W;
        const float sink=held ? 0.8f : 0,pcx=r.x+r.w*(right ? 0.7f : 0.3f),pcy=r.y+r.h*0.5f,rx=r.w*0.62f,ry=r.h*0.44f;
        auto dp=[&](float x,float y) {return palmEllipse(x-pcx,y-pcy,rx,ry);};
        const float x0=right ? r.x-3 : r.x,y0=r.y-3,x1=right ? r.x+r.w : r.x+r.w+3,y1=r.y+r.h+3;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y)-2);},[&](float,float y,Rgb) {
            // The notch's wall: shadowed above, catching light below.
            return mix(Rgb{10,10,12},look.wallDark,clamp01((y-pcy)/ry*0.5f+0.5f));
        });
        auto face=[&](float x,float y) {return dp(x,y-sink)+0.3f;};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-sink-pcy+ry)/(2*ry));
            Rgb c=mix(Rgb{58,60,66},Rgb{22,23,26},t);
            const float h=std::hypot((x-pcx+rx*0.15f)/(rx*0.6f),(y-sink-pcy+ry*0.4f)/(ry*0.45f));
            c=c+Rgb{34,35,38}*std::pow(clamp01(1-h),1.6f);
            c=c*(1-0.3f*clamp01(1+face(x,y)/2));
            return held ? c*(0.6f+0.15f*clamp01(-face(x,y-1.5f)/3)) : c;
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(face(x,y)+0.7f)-0.35f)*(held ? 0.1f : 0.4f)*clamp01((pcy+sink-y)/ry);
        },[](float,float,Rgb) {return Rgb{150,154,162};});
    }
    if(!up || !dn || apps.size()!=4)return;
    auto centre=[&](const DeviceButton* b) {
        const SDL_Rect r=shifted(b->bounds);
        return std::pair<float,float>{r.x+r.w*0.5f,r.y+r.h*0.5f};
    };
    const SDL_Rect a=shifted(up->bounds),b=shifted(dn->bounds);
    // The troughs: a stadium round each pair of app keys and a rounded box round the scroll keys,
    // blended into one shape.
    const float podR=apps[0]->bounds.w*0.5f+4;
    const auto [c0x,cy]=centre(apps[0]);
    const float c1x=centre(apps[1]).first,c2x=centre(apps[2]).first,c3x=centre(apps[3]).first;
    const SDL_Rect mid{a.x-7,a.y-6,a.w+14,b.y+b.h-a.y+12};
    auto smin=[](float p,float q,float k) {const float h=std::max(k-std::fabs(p-q),0.f)/k;return std::min(p,q)-h*h*k*0.25f;};
    auto trough=[&](float x,float y) {
        const float l=segment(x,y,c0x,cy,c1x,cy)-podR,r=segment(x,y,c2x,cy,c3x,cy)-podR;
        return smin(smin(l,r,10),deviceRoundedDistance(mid,20,x,y),12);
    };
    const float tx0=c0x-podR-4,tx1=c3x+podR+4,ty0=mid.y-4,ty1=mid.y+mid.h+4;
    canvas.paint(tx0,ty0,tx1,ty1,[&](float x,float y) {return canvas.edge(trough(x,y));},[&](float x,float y,Rgb c) {
        // The floor a step darker; the upper wall faces away from the light, the lower one into it.
        const float gy=(trough(x,y+1)-trough(x,y-1))*0.5f,wall=clamp01(1+trough(x,y)/4);
        c=c*0.9f;
        c=mix(c,look.wallDark,wall*clamp01(-gy)*0.8f);
        return mix(c,look.lip,wall*clamp01(gy)*0.45f);
    });
    canvas.paint(tx0,ty0,tx1,ty1,[&](float x,float y) {
        const float gy=(trough(x,y+1)-trough(x,y-1))*0.5f;
        return canvas.edge(std::fabs(trough(x,y)-0.5f)-0.45f)*clamp01(gy)*0.6f;
    },[&](float,float,Rgb) {return look.lip;});

    // A silver dome of outline d: lit from the upper left, darker to the rim, with a fine light
    // edge along its top. Held, it sinks and darkens.
    const Rgb gap{14,15,17};
    auto paintCap=[&](float x0,float y0,float x1,float y1,float kcx,float kcy,float rx,float ry,bool held,auto d) {
        const float sink=held ? 0.9f : 0;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)-2.2f);},
                     [&](float,float,Rgb) {return gap;});
        auto face=[&](float x,float y) {return d(x,y-sink);};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-sink-kcy+ry)/(2*ry));
            Rgb c=mix(look.capTop,look.capFoot,t);
            const float r=std::hypot((x-kcx+rx*0.28f)/(rx*0.7f),(y-sink-kcy+ry*0.34f)/(ry*0.62f));
            c=c+Rgb{44,44,44}*std::pow(clamp01(1-r),1.6f)+Rgb{3,3,3}*speckle(x,y);
            c=c*(1-0.3f*clamp01(1+face(x,y)/2.6f));
            return held ? c*(0.74f+0.12f*clamp01(-face(x,y-1.8f)/3)) : c;
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(face(x,y)+0.8f)-0.35f)*(held ? 0.12f : 0.5f)*clamp01((kcy+sink-y)/ry);
        },[](float,float,Rgb) {return Rgb{246,247,250};});
    };
    for(const auto* button:apps) {
        const bool held=down(button->key);
        const auto [kcx,kcy]=centre(button);
        const float R=button->bounds.w*0.5f-3;
        paintCap(kcx-R-4,kcy-R-4,kcx+R+4,kcy+R+5,kcx,kcy,R,R,held,
                 [&](float x,float y) {return std::hypot(x-kcx,y-kcy)-R;});
        const float sy=kcy+(held ? 0.9f : 0),k=1.f;
        const Rgb ink=held ? Rgb{40,41,44} : Rgb{50,52,56};
        canvas.paint(kcx-R,sy-R,kcx+R,sy+R,[&](float x,float y) {
            return canvas.edge(visorIconDistance(button->icon,(x-kcx)/k,(y-sy)/k)*k-0.65f*k);
        },[&](float,float,Rgb) {return ink;});
    }
    // The ridge of body between the scroll keys, lit along its top.
    const SDL_Rect ridge{a.x-3,a.y+a.h+3,a.w+6,b.y-a.y-a.h-6};
    auto dr=[&](float x,float y) {return deviceRoundedDistance(ridge,ridge.h*0.5f,x,y);};
    canvas.paint(ridge.x-2,ridge.y-2,ridge.x+ridge.w+2,ridge.y+ridge.h+2,[&](float x,float y) {return canvas.edge(dr(x,y));},
                 [&](float x,float y,Rgb) {
        return mix(look.body*1.06f,look.body*0.86f,clamp01((y-ridge.y)/ridge.h))+Rgb{1,1,1}*look.speck*speckle(x,y);
    });
    canvas.paint(ridge.x-2,ridge.y-2,ridge.x+ridge.w+2,ridge.y+ridge.h+2,[&](float x,float y) {
        return canvas.edge(std::fabs(dr(x,y)+0.6f)-0.35f)*0.5f*clamp01((ridge.y+ridge.h*0.5f-y)/(ridge.h*0.5f));
    },[&](float,float,Rgb) {return look.rim;});
    // Scroll keys: half domes, round on their outer side and flat where they face the ridge.
    for(const auto* button:{up,dn}) {
        const SDL_Rect r=shifted(button->bounds);
        const bool isUp=button==up;
        const float kcx=r.x+r.w*0.5f,flat=isUp ? r.y+r.h : float(r.y);
        auto dome=[&,isUp,kcx,flat](float x,float y) {
            const float e=palmEllipse(x-kcx,y-flat,r.w*0.5f,float(r.h)),f=isUp ? y-flat : flat-y;
            const float k=3,h=std::max(k-std::fabs(e-f),0.f)/k;
            return std::max(e,f)+h*h*k*0.25f;
        };
        paintCap(r.x-4,r.y-4,r.x+r.w+4,r.y+r.h+5,kcx,r.y+r.h*0.5f,r.w*0.5f,r.h*0.5f,down(button->key),dome);
    }
}

// A Visor Edge anodised colour: the bead-blasted face, the bright cut chamfer round its edge, the
// side falling away under it, and the key wells' walls, shadowed at the top and lit at the foot.
struct VisorEdgeLook { Rgb face, chamfer, side, wellTop, wellFoot; float speck; };
const VisorEdgeLook visorEdgeLooks[] = {
    {Rgb{194,195,200},Rgb{238,239,242},Rgb{118,119,124},Rgb{118,119,124},Rgb{230,231,235},4}, // silver
    {Rgb{68,106,168},Rgb{150,182,228},Rgb{32,52,92},Rgb{32,52,92},Rgb{132,166,216},4},       // blue
    {Rgb{186,36,54},Rgb{238,122,132},Rgb{102,14,26},Rgb{102,14,26},Rgb{228,102,114},4},      // red
};
const VisorEdgeLook& visorEdgeLook(DeviceControlStyle style) {
    return visorEdgeLooks[int(style)-int(DeviceControlStyle::visorEdgeSilver)];
}

// Visor Edge: one flat anodised face lit from above, its lower corners rounded, a bright cut
// chamfer round the edge. Each app key is a satin metal dome with an engraved mark in a round
// well; the scroll keys share one capsule with two domes in a tall well between the pairs.
void paintVisorEdgeControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                            const VisorEdgeLook& look) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(look.face*1.04f,look.face*0.93f,y/H)+Rgb{1,1,1}*look.speck*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.05f*t*t);
    });
    // The glass's lower edge.
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{14,15,17};});
    // The edge: the bright chamfer, then the side falling away into the rounded lower corners.
    const auto body=smoothChin(W,H,0,14);
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(std::fabs(body(x,y)+3.4f)-1.1f)*0.8f;},
                 [&](float,float,Rgb) {return look.chamfer;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(-body(x,y)-2.2f);},[&](float x,float y,Rgb) {
        return mix(look.side,look.side*0.6f,clamp01(1+body(x,y)/2.2f));
    });
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(-body(x,y));},[](float,float,Rgb) {return palmBackdrop;});

    // A well of outline d (negative inside), its wall shadowed at the top and lit at the foot, the
    // cut lip along its lower rim catching the light, and a dark gap round the key, inset units in.
    auto paintWell=[&](float x0,float y0,float x1,float y1,float cy,float ry,float inset,auto d) {
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float,float y,Rgb) {
            return mix(look.wellTop,look.wellFoot,clamp01((y-cy)/ry*0.6f+0.5f));
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)+0.5f)-0.4f)*0.7f*clamp01((y-cy)/ry);
        },[&](float,float,Rgb) {return look.chamfer;});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)+inset);},
                     [&](float,float,Rgb) {return Rgb{22,22,24};});
    };
    // A satin metal face of outline d, a low dome lit from the upper left with a fine light edge
    // along its top; held, it sinks and darkens.
    auto paintMetal=[&](float x0,float y0,float x1,float y1,float kcx,float kcy,float rx,float ry,bool held,
                        Rgb top,Rgb foot,auto d) {
        const float sink=held ? 0.8f : 0;
        auto face=[&](float x,float y) {return d(x,y-sink);};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-sink-kcy+ry)/(2*ry));
            Rgb c=mix(top,foot,t);
            const float r=std::hypot((x-kcx+rx*0.3f)/(rx*0.75f),(y-sink-kcy+ry*0.35f)/(ry*0.6f));
            c=c+Rgb{30,30,30}*std::pow(clamp01(1-r),1.5f)+Rgb{4,4,4}*speckle(x*1.7f,y*1.7f);
            c=c*(1-0.22f*clamp01(1+face(x,y)/2.4f));
            return held ? c*(0.76f+0.1f*clamp01(-face(x,y-1.6f)/3)) : c;
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(face(x,y)+0.7f)-0.3f)*(held ? 0.1f : 0.45f)*clamp01((kcy+sink-y)/ry);
        },[](float,float,Rgb) {return Rgb{248,248,250};});
    };
    const Rgb capTop{212,213,217},capFoot{146,147,153};
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key==keyIdUp) {up=&b;continue;}
        if(b.key==keyIdDown) {dn=&b;continue;}
        const SDL_Rect r=shifted(b.bounds);
        const float kcx=r.x+r.w*0.5f,kcy=r.y+r.h*0.5f,Rw=r.w*0.5f-1,Rc=Rw-4.5f;
        const bool held=down(b.key);
        paintWell(kcx-Rw-1,kcy-Rw-1,kcx+Rw+1,kcy+Rw+1,kcy,Rw,Rw-Rc-1.2f,[&](float x,float y) {return std::hypot(x-kcx,y-kcy)-Rw;});
        paintMetal(kcx-Rc-1,kcy-Rc-1,kcx+Rc+1,kcy+Rc+2,kcx,kcy,Rc,Rc,held,capTop,capFoot,
                   [&](float x,float y) {return std::hypot(x-kcx,y-kcy)-Rc;});
        // The engraved mark: a dark cut with its lower wall catching the light.
        const float sy=kcy+(held ? 0.8f : 0),k=Rc/14.5f;
        auto mark=[&](float x,float y) {return visorIconDistance(b.icon,(x-kcx)/k,(y-sy)/k)*k-0.55f;};
        canvas.paint(kcx-Rc,sy-Rc,kcx+Rc,sy+Rc,[&](float x,float y) {return canvas.edge(mark(x,y-0.7f))*0.6f;},
                     [&](float,float,Rgb) {return Rgb{236,237,240}*(held ? 0.8f : 1.f);});
        canvas.paint(kcx-Rc,sy-Rc,kcx+Rc,sy+Rc,[&](float x,float y) {return canvas.edge(mark(x,y));},
                     [&](float,float,Rgb) {return held ? Rgb{92,93,98} : Rgb{112,114,120};});
    }
    if(!up || !dn)return;
    // The scroll well and its capsule: two halves that rock, split level with the bounds' join.
    const SDL_Rect a=shifted(up->bounds),b=shifted(dn->bounds);
    const float cx=a.x+a.w*0.5f,top=a.y,bottom=b.y+b.h,split=b.y,rw=a.w*0.5f-0.5f,rc=rw-4;
    paintWell(cx-rw-1,top-1,cx+rw+1,bottom+1,(top+bottom)*0.5f,(bottom-top)*0.5f,rw-rc-1.2f,[&](float x,float y) {
        return segment(x,y,cx,top+rw+0.5f,cx,bottom-rw-0.5f)-rw;
    });
    for(const auto* button:{up,dn}) {
        const bool isUp=button==up,held=down(button->key);
        const float y0=isUp ? top : split,y1=isUp ? split : bottom;
        auto capsule=[&](float x,float y) {
            const float d=segment(x,y,cx,top+rw+0.5f,cx,bottom-rw-0.5f)-rc;
            return std::max(d,isUp ? y-split+0.25f : split+0.25f-y);
        };
        paintMetal(cx-rc-1,y0,cx+rc+1,y1,cx,(y0+y1)*0.5f,rc,(y1-y0)*0.5f,held,capTop*0.88f,capFoot*0.92f,capsule);
        // The dome on this half, standing proud of the capsule.
        const float dcy=isUp ? top+rw+0.5f : bottom-rw-0.5f,dr=rc-2.5f;
        paintMetal(cx-dr-2,dcy-dr-2,cx+dr+2,dcy+dr+3,cx,dcy,dr,dr,held,capTop,capFoot,
                   [&](float x,float y) {return std::hypot(x-cx,y-dcy)-dr;});
    }
}

// Glyphs on the silkscreen discs, filled: signed distance in LCD pixels from the disc centre.
float silkscreenDiscGlyph(SilkscreenIcon icon, float x, float y) {
    switch(icon) {
        case SilkscreenIcon::home: {
            // A house seen from the front left: gable end, roof running back, side wall with a door.
            const std::array<std::array<float,2>,5> gable{{{-12,1},{-5,-7},{2,1},{2,11},{-12,11}}};
            const std::array<std::array<float,2>,4> roof{{{-4,-9},{6,-12},{13,-4},{3,-1}}};
            const std::array<std::array<float,2>,4> side{{{4,1},{12,-2},{12,8},{4,11}}};
            float d=std::min({polygon(x,y,gable),polygon(x,y,roof),polygon(x,y,side),box(x,y,8,-14,10.5f,-8)});
            d=std::max(d,-(segment(x,y,-6,-7.6f,3.6f,-0.2f)-0.8f));
            d=std::max(d,-box(x,y,6.2f,3,9.4f,10));
            return std::max(d,-box(x,y,-8,3,-4,7));
        }
        case SilkscreenIcon::menu: {
            // A pull-down: a title bar with a small arrow over a list.
            const std::array<std::array<float,2>,3> arrow{{{-8.2f,-8.4f},{-4,-8.4f},{-6.1f,-6.2f}}};
            float d=std::max(box(x,y,-10,-10.5f,10,-4.5f),-polygon(x,y,arrow));
            float list=box(x,y,-7,-2.5f,7,10.5f);
            for(float row:{0.9f,4.3f,7.7f})list=std::max(list,-box(x,y,-8,row-0.6f,8,row+0.6f));
            return std::min(d,list);
        }
        case SilkscreenIcon::favorites: {
            std::array<std::array<float,2>,10> p;
            for(int i=0;i<10;++i) {
                const float a=degrees(-90+36*i),r=i%2 ? 5 : 11.5f;
                p[i]={r*std::cos(a),r*std::sin(a)+1};
            }
            return polygon(x,y,p);
        }
        case SilkscreenIcon::calc: {
            // Four rounded keys in a square, with plus, divide, times and equals cut out.
            float d=1e9f;
            for(float kx:{-5.4f,5.4f})for(float ky:{-5.4f,5.4f})d=std::min(d,box(x,y,kx-2.6f,ky-2.6f,kx+2.6f,ky+2.6f)-2);
            auto cut=[&](float v) {d=std::max(d,-(v-0.75f));};
            cut(std::min(segment(x,y,-8,-5.4f,-2.8f,-5.4f),segment(x,y,-5.4f,-8,-5.4f,-2.8f)));
            cut(std::min({segment(x,y,2.8f,-5.4f,8,-5.4f),std::hypot(x-5.4f,y+7.9f)-0.3f,std::hypot(x-5.4f,y+2.9f)-0.3f}));
            cut(std::min(segment(x,y,-7.4f,3.4f,-3.4f,7.4f),segment(x,y,-7.4f,7.4f,-3.4f,3.4f)));
            cut(std::min(segment(x,y,2.8f,4.1f,8,4.1f),segment(x,y,2.8f,6.7f,8,6.7f)));
            return d;
        }
        case SilkscreenIcon::find:
            return std::min(ring(x,y,2.5f,-2.5f,6.3f)-1.8f,segment(x,y,-2.6f,2.6f,-8.6f,8.6f)-2.3f);
        case SilkscreenIcon::hotSync: {
            // Two arrows chasing each other clockwise round a circle.
            float d=1e9f;
            for(float a0:{190.f,10.f}) {
                const float a1=degrees(a0+118),c=std::cos(a1),s=std::sin(a1);
                const std::array<std::array<float,2>,3> head{{{9*c-5.5f*s,9*s+5.5f*c},{14.5f*c,14.5f*s},{3.5f*c,3.5f*s}}};
                d=std::min({d,arc(x,y,0,0,9,degrees(a0),a1)-2.2f,polygon(x,y,head)});
            }
            return d;
        }
        default: return 1e9f;
    }
}

// Printed silkscreen colours and sizes; mark scales the clock and brightness glyphs and label the
// abc and 123 labels (mark when 0).
struct SilkscreenLook {
    Rgb panelTop, panelBottom, edge, ink, discTop, discBottom, glyph;
    float vignette, line, discInset, mark, label{0};
};

void paintT415Silkscreen(Canvas& canvas, const DeviceSilkscreen& silk);
void paintPilotSilkscreen(Canvas& canvas, const DeviceSilkscreen& silk);
float tg50TextDistance(const char* text, float x, float y, float size);
float tg50TextWidth(const char* text, float size);

// A Treo body colour: the paint, the lit line along its edges, the shadowed wall round each key
// hole, and whether the keyboard is backlit (the 270 and 300).
struct TreoLook { Rgb body, rim, wall; float speck; bool backlit; };
const TreoLook treoLooks[] = {
    {Rgb{148,152,157},Rgb{206,210,214},Rgb{78,81,86},4,false},   // silver: 180 and 180g
    {Rgb{148,162,184},Rgb{206,218,234},Rgb{72,82,100},4,false},  // blue silver: 90
    {Rgb{100,114,140},Rgb{160,176,202},Rgb{44,52,66},4,true},    // slate: 270
    {Rgb{196,195,190},Rgb{238,237,233},Rgb{108,107,104},4,true}, // light silver: 300
};
const TreoLook& treoLook(DeviceControlStyle style) {
    return treoLooks[int(style)-int(DeviceControlStyle::treoSilver)];
}

// What's printed on the Treo 90-300 keyboard's oval keys, in treoKey order: the white face letter
// and the blue Option character at its upper right. A digit there gets a blue arc round the cap.
enum class TreoKeyMark { none, contrast, backspace, option, fullStop, enter };
struct TreoKeyLegend { const char* face; const char* alt; TreoKeyMark mark; };
const TreoKeyLegend treoKeyLegends[30]={
    {"Q","",TreoKeyMark::contrast},{"W","@",TreoKeyMark::none},{"E","$",TreoKeyMark::none},{"R","/",TreoKeyMark::none},
    {"T","*",TreoKeyMark::none},{"Y","1",TreoKeyMark::none},{"U","2",TreoKeyMark::none},{"I","3",TreoKeyMark::none},
    {"O","#",TreoKeyMark::none},{"P","\"",TreoKeyMark::none},
    {"A","%",TreoKeyMark::none},{"S","(",TreoKeyMark::none},{"D",")",TreoKeyMark::none},{"F","-",TreoKeyMark::none},
    {"G","+",TreoKeyMark::none},{"H","4",TreoKeyMark::none},{"J","5",TreoKeyMark::none},{"K","6",TreoKeyMark::none},
    {"L","'",TreoKeyMark::none},{"","",TreoKeyMark::backspace},
    {"","",TreoKeyMark::option},{"Z",":",TreoKeyMark::none},{"X","!",TreoKeyMark::none},{"C","?",TreoKeyMark::none},
    {"V","'",TreoKeyMark::none},{"B","7",TreoKeyMark::none},{"N","8",TreoKeyMark::none},{"M","9",TreoKeyMark::none},
    {"","",TreoKeyMark::fullStop},{"","",TreoKeyMark::enter},
};

// Handspring Treo 90-300: one painted body over the whole strip, lit from above, its sides
// rolling into a broad rounded lower end. Keyboard keys are black tilted ovals with white letters
// and blue Option characters (Option itself pale blue), each in a dark gap with a lit lip; the app
// keys ovals in the body's paint tilted along the arch, the scroll keys two domes bowed round each
// other.
// With the keyboard hidden (or on the 180g) only the app key part is drawn.
void paintTreoControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       const DeviceControlView& view, const TreoLook& look, bool keyboardLit) {
    const bool keyboard=view.keyboard && profile.keyboardHeight>0;
    const float W=width,H=keyboard ? profile.height : profile.height-profile.keyboardHeight;
    const int ox=(width-profile.width)/2;
    // Main keys move up by the keyboard's rows when it's hidden.
    const int dy=view.keyboard ? 0 : profile.keyboardHeight;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto place=[&](const DeviceButton& b) {
        SDL_Rect r=b.bounds;r.x+=ox;
        if(b.section==DeviceControlSection::main)r.y-=dy;
        return r;
    };
    // The outline: straight sides into a lower end shaped as a superellipse 103 units deep,
    // reaching the strip's last row in the middle; negative inside.
    const float a=W*0.5f,depth=103,yc=H-1-depth,n=2.7f;
    auto outline=[&](float x,float y) {
        const float dx=std::fabs(x-a);
        if(y<=yc)return dx-a;
        auto f=[&](float px,float py) {return std::pow(px/a,n)+std::pow(std::max(0.f,py-yc)/depth,n)-1;};
        const float e=0.3f,f0=f(dx,y),gx=(f(dx+e,y)-f(std::max(0.f,dx-e),y))/(2*e),gy=(f(dx,y+e)-f(dx,y-e))/(2*e);
        return f0/std::max(1e-4f,std::hypot(gx,gy));
    };
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(outline(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(look.body*1.08f,look.body*0.88f,std::pow(y/H,1.1f));
        c=c+Rgb{1,1,1}*look.speck*speckle(x,y);
        const float t=std::fabs(x-a)/a;
        // The face rolls away within 7 units of the outline.
        const float roll=clamp01(1+outline(x,y)/7);
        return c*(1-0.1f*t*t)*(1-0.45f*roll*roll);
    });
    // A fine lit line along the turn of the lower end, fading out up the sides.
    canvas.paint(0,std::max(0.f,yc),W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(outline(x,y)+5.8f)-0.45f)*0.4f*clamp01((y-yc)/40);
    },[&](float,float,Rgb) {return look.rim;});
    // The glass's lower edge, then the light along the moulding under it.
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.4f);},[](float,float,Rgb) {return Rgb{14,15,17};});
    canvas.paint(0,0,W,8,[&](float x,float y) {return canvas.edge(std::fabs(y-3.6f)-0.8f)*0.55f*canvas.edge(outline(x,y));},
                 [&](float,float,Rgb) {return look.rim;});

    // A key hole of outline d (negative inside): a dark gap with a lit lip below it and a shadow
    // above, then the cap inset by gap, sinking and darkening while held. cap gives the cap's
    // colour at a point from t (0 top, 1 foot) and the highlight weight.
    auto key=[&](float x0,float y0,float x1,float y1,float kcy,float ry,bool held,float gap,auto d,Rgb top,Rgb foot,
                 float shine) {
        const float sink=held ? 0.8f : 0;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)-0.7f)-0.5f)*clamp01((y-kcy)/ry+0.3f)*0.7f;
        },[&](float,float,Rgb) {return look.rim;});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)-0.7f)-0.5f)*clamp01((kcy-y)/ry+0.2f)*0.5f;
        },[&](float,float,Rgb) {return look.wall;});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},[](float,float,Rgb) {return Rgb{12,12,14};});
        auto face=[&](float x,float y) {return d(x,y-sink)+gap;};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-sink-kcy+ry)/(2*ry));
            Rgb c=mix(top,foot,t);
            // A soft highlight high on the cap, and the cap darkening into its edge.
            c=c+Rgb{1,1,1}*shine*std::pow(clamp01(1-std::fabs(t-0.25f)*3),2.f)*clamp01(-face(x,y)/3);
            c=c*(1-0.28f*clamp01(1+face(x,y)/2.4f));
            return held ? c*0.7f : c;
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
            return canvas.edge(std::fabs(face(x,y)+0.7f)-0.3f)*(held ? 0.1f : 0.35f)*clamp01((kcy+sink-y)/ry);
        },[&](float,float,Rgb c) {return c*1.6f+Rgb{20,20,20};});
    };
    // Rotated ellipse and rounded box distances about a centre.
    auto tilted=[](float cx,float cy,float angle,float rx,float ry) {
        const float c=std::cos(angle),s=std::sin(angle);
        return [=](float x,float y) {
            const float px=x-cx,py=y-cy;
            return palmEllipse(px*c+py*s,-px*s+py*c,rx,ry);
        };
    };

    const bool lid=treoLidShown(profile,view);
    if(keyboard && !lid) {
        const Rgb white=keyboardLit && look.backlit ? Rgb{206,240,252} : Rgb{238,240,242};
        const Rgb blue=keyboardLit && look.backlit ? Rgb{120,222,252} : Rgb{72,186,226};
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            if(b.section!=DeviceControlSection::keyboard)continue;
            const SDL_Rect r=place(b);
            const bool held=down(b.key);
            const float kcx=r.x+r.w*0.5f,kcy=r.y+r.h*0.5f,sink=held ? 0.8f : 0;
            const int index=b.key-keyIdKeyboard;
            const bool oval=r.w<30;
            const bool option=index==20;
            // The ovals lean 40 degrees, long axis to the upper right; the pills follow the rows'
            // dip, the left one rising to the right and the right one falling.
            const float lean=oval ? degrees(-40) : index==30 ? degrees(-4) : index==35 ? degrees(4) : 0.f;
            const float c=std::cos(lean),s=std::sin(lean),hw=r.w*0.5f-0.5f,hh=r.h*0.5f-0.5f;
            auto d=[&](float x,float y) {
                if(oval) return palmEllipse((x-kcx)*c+(y-kcy)*s,-(x-kcx)*s+(y-kcy)*c,13.f,10.4f);
                const float px=(x-kcx)*c+(y-kcy)*s,py=-(x-kcx)*s+(y-kcy)*c;
                return deviceRoundedDistance(SDL_Rect{int(-hw),int(-hh),int(2*hw),int(2*hh)},hh,px,py);
            };
            const Rgb top=option ? Rgb{150,218,240} : Rgb{66,69,76},foot=option ? Rgb{74,170,208} : Rgb{24,25,28};
            key(r.x-1.f,r.y-1.f,r.x+r.w+1.f,r.y+r.h+1.f,kcy,r.h*0.5f,held,1.15f,d,top,foot,option ? 30.f : 26.f);
            const float gx=kcx,gy=kcy+sink;
            const Rgb ink=held ? white*0.8f : white,alt=held ? blue*0.8f : blue;
            auto text=[&](const char* t,float tx,float ty,float size,float weight,Rgb colour) {
                const float half=tg50TextWidth(t,size)*0.5f+1.5f,ty0=ty-3*size;
                canvas.paint(tx-half,ty0-1,tx+half,ty0+6*size+1,[&](float x,float y) {
                    return canvas.edge(tg50TextDistance(t,x-tx,y-ty0,size)-weight);
                },[&](float,float,Rgb) {return colour;});
            };
            auto mark=[&](float mx,float my,float reach,Rgb colour,auto distance) {
                canvas.paint(mx-reach,my-reach,mx+reach,my+reach,[&](float x,float y) {
                    return canvas.edge(distance(x-mx,y-my));
                },[&](float,float,Rgb) {return colour;});
            };
            // A blue arc just inside the cap's rim from its upper left over to its right, on the
            // number keys.
            auto numberArc=[&]() {
                canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
                    const float e=d(x,y-sink)+2.6f,ang=std::atan2(-(y-gy),x-gx)/0.017453293f;
                    const float span=clamp01((ang+40)/14)*clamp01((150-ang)/14);
                    return canvas.edge(std::fabs(e)-0.6f)*span;
                },[&](float,float,Rgb) {return alt;});
            };
            if(index==31) {
                // 0: three white dots low on the left, the blue 0 and its arc.
                for(float k:{-6.f,-3.6f,-1.2f})mark(gx+k,gy+4.6f,1.5f,ink,[](float u,float v) {return std::hypot(u,v)-0.9f;});
                text("0",gx+4,gy-3.2f,1.2f,0.62f,alt);
                numberArc();
                continue;
            }
            if(index==30) {
                // Find's blue magnifier on the left, Shift's white arrow on the right.
                mark(gx-10,gy,6,alt,[](float u,float v) {
                    return std::min(ring(u,v,1.2f,-1.2f,2.5f)-0.5f,segment(u,v,-0.6f,0.6f,-3.6f,3.6f)-0.75f);
                });
                mark(gx+12,gy,6,ink,[](float u,float v) {
                    const std::array<std::array<float,2>,7> p{{{0,-4.4f},{4,-0.4f},{1.7f,-0.4f},{1.7f,3.8f},{-1.7f,3.8f},
                                                              {-1.7f,-0.4f},{-4,-0.4f}}};
                    return polygon(u,v,p)+0.1f;
                });
                continue;
            }
            if(index==35) {
                // Menu's white stylus tapping on the left, Home's blue house on the right.
                mark(gx-11,gy,6,ink,[](float u,float v) {
                    return std::min(segment(u,v,3.4f,-4.4f,-1.8f,1.8f)-0.55f,std::hypot(u+2.5f,v-2.6f)-1.4f);
                });
                mark(gx+11,gy,6,alt,[](float u,float v) {
                    const std::array<std::array<float,2>,5> p{{{0,-4.4f},{4,-0.8f},{4,3.8f},{-4,3.8f},{-4,-0.8f}}};
                    return std::min(std::fabs(polygon(u,v,p))-0.45f,std::fabs(box(u,v,-1.4f,0.6f,1.4f,3.8f))-0.4f);
                });
                continue;
            }
            if(index==32 || index<0 || index>=30)continue;
            const auto& legend=treoKeyLegends[index];
            const bool digit=legend.alt[0]>='0' && legend.alt[0]<='9';
            if(*legend.face)text(legend.face,gx-2.6f,gy+2.2f,1.2f,0.8f,ink);
            if(digit) {
                text(legend.alt,gx+4,gy-3.2f,1.2f,0.62f,alt);
                numberArc();
            } else if(*legend.alt)text(legend.alt,gx+5.2f,gy-5.4f,0.95f,0.55f,alt);
            switch(legend.mark) {
                case TreoKeyMark::contrast:
                    // A circle, its right half filled.
                    mark(gx+5.2f,gy-5.4f,4,alt,[](float u,float v) {
                        const float c=std::hypot(u,v);
                        return std::min(std::fabs(c-2.1f)-0.45f,std::max(c-2.1f,-u));
                    });
                    break;
                case TreoKeyMark::backspace:
                    mark(gx,gy,8,ink,[](float u,float v) {
                        const std::array<std::array<float,2>,3> head{{{-6,0},{-2.2f,-3.4f},{-2.2f,3.4f}}};
                        return std::min(polygon(u,v,head),segment(u,v,-3,0,5,0)-0.95f);
                    });
                    break;
                case TreoKeyMark::enter:
                    mark(gx,gy,8,ink,[](float u,float v) {
                        const std::array<std::array<float,2>,3> head{{{-6,1.6f},{-2.2f,-1.8f},{-2.2f,5}}};
                        return std::min({polygon(u,v,head),segment(u,v,4.4f,-4.6f,4.4f,1.6f)-0.95f,
                                         segment(u,v,4.4f,1.6f,-3,1.6f)-0.95f});
                    });
                    break;
                case TreoKeyMark::fullStop:
                    mark(gx-1,gy+3,3,ink,[](float u,float v) {return std::hypot(u,v)-1.3f;});
                    break;
                default: break;
            }
        }
    }

    // The closed lid over the keyboard, down to just above the app keys: the body's paint a touch
    // lighter, rolling at the sides as the body does, a lit lip along its lower edge and a soft
    // shadow under it. The glass line and moulding light along the top are drawn again over it.
    if(lid) {
        auto lidEdge=[&](float x) {return treoLidEdge(x-ox);};
        canvas.paint(0,140,W,160,[&](float x,float y) {
            const float e=y-lidEdge(x);
            return e<0 ? 0.f : canvas.edge(outline(x,y))*0.5f*clamp01(1-e/4);
        },[&](float,float,Rgb c) {return c*0.4f;});
        canvas.paint(0,1,W,160,[&](float x,float y) {
            return canvas.edge(outline(x,y))*canvas.edge(y-lidEdge(x))*canvas.edge(1.4f-y);
        },[&](float x,float y,Rgb) {
            Rgb c=mix(look.body*1.12f,look.body*0.94f,clamp01(y/150));
            c=c+Rgb{1,1,1}*look.speck*speckle(x,y);
            const float t=std::fabs(x-a)/a,roll=clamp01(1+outline(x,y)/7);
            return c*(1-0.1f*t*t)*(1-0.45f*roll*roll);
        });
        canvas.paint(0,140,W,160,[&](float x,float y) {
            return canvas.edge(std::fabs(y-lidEdge(x)+1.5f)-0.5f)*0.6f*canvas.edge(outline(x,y)+3);
        },[&](float,float,Rgb) {return look.rim;});
        canvas.paint(0,140,W,160,[&](float x,float y) {
            return canvas.edge(std::fabs(y-lidEdge(x)+0.3f)-0.35f)*0.5f*canvas.edge(outline(x,y));
        },[&](float,float,Rgb) {return look.wall;});
        canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.4f);},[](float,float,Rgb) {return Rgb{14,15,17};});
        canvas.paint(0,0,W,8,[&](float x,float y) {return canvas.edge(std::fabs(y-3.6f)-0.8f)*0.55f*canvas.edge(outline(x,y));},
                     [&](float,float,Rgb) {return look.rim;});
    }

    // App keys: ovals in the body's paint, a little lighter, in an arch, the outer ones tilted most;
    // the icons sit upright, printed dark.
    const Rgb silverTop=look.body*1.3f+Rgb{14,14,14},silverFoot=look.body*0.84f;
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main)continue;
        if(b.key==keyIdUp) {up=&b;continue;}
        if(b.key==keyIdDown) {dn=&b;continue;}
        const SDL_Rect r=place(b);
        const bool held=down(b.key);
        const float kcx=r.x+r.w*0.5f,kcy=r.y+r.h*0.5f;
        const float lean=degrees(b.key==keyIdHard1 ? 16 : b.key==keyIdHard2 ? 8 : b.key==keyIdHard3 ? -8 : -16);
        const auto d=tilted(kcx,kcy,lean,18.6f,11.2f);
        key(r.x-1.f,r.y-1.5f,r.x+r.w+1.f,r.y+r.h+1.5f,kcy,r.h*0.5f,held,1.6f,d,silverTop,silverFoot,30);
        const float sy=kcy+(held ? 0.8f : 0),k=0.7f;
        const Rgb ink=held ? look.body*0.3f : look.body*0.38f;
        canvas.paint(kcx-11,sy-10,kcx+11,sy+10,[&](float x,float y) {
            return canvas.edge(visorIconDistance(b.icon,(x-kcx)/k,(y-sy)/k)*k-0.6f);
        },[&](float,float,Rgb) {return ink;});
    }
    // Scroll keys, plain wide lenses: Up's top edge arches 9 units over its ends and its lower
    // edge bows up 4 in the middle. Down's top follows Up's lower edge, so the gap between them
    // arches, and its foot curves 5 units up to its ends. Their ends are rounded.
    for(const auto* button:{up,dn}) {
        if(!button)continue;
        const SDL_Rect r=place(*button);
        const bool isUp=button==up;
        const float kcx=r.x+r.w*0.5f,rx=r.w*0.5f,arch=9,bow=4;
        auto d=[=](float x,float y) {
            const float u=(x-kcx)/rx,cu=std::max(-1.f,std::min(1.f,u));
            // Outer edge (Up's top, Down's bottom) and inner edge, as distances along y scaled by
            // their slopes; then the sides, all joined with rounded corners.
            const float outerY=isUp ? r.y+arch*cu*cu : r.y+r.h-bow-5*cu*cu;
            const float innerY=(isUp ? r.y+r.h : r.y)-bow*(1-cu*cu);
            const float so=std::sqrt(1+std::pow(2*(isUp ? arch : 5)*cu/rx,2.f)),si=std::sqrt(1+std::pow(2*bow*cu/rx,2.f));
            const float outer=(isUp ? outerY-y : y-outerY)/so,inner=(isUp ? y-innerY : innerY-y)/si;
            const float side=std::fabs(x-kcx)-rx;
            auto smax=[](float p,float q,float k) {const float h=std::max(k-std::fabs(p-q),0.f)/k;return std::max(p,q)+h*h*k*0.25f;};
            return smax(smax(outer,inner,3),side,7);
        };
        key(r.x-1.f,r.y-bow-1,r.x+r.w+1.f,r.y+r.h+1.5f,r.y+r.h*0.5f,r.h*0.5f,down(button->key),1.4f,d,silverTop,silverFoot,30);
    }
}

// A Tungsten slider colour: the face's paint, the lit line along its edges, the underside rolling
// away below the face, the app key and five-way caps, the dark grooves round them and the icons.
struct TungstenTLook { Rgb body, rim, under, cap, groove, ink; };
const TungstenTLook tungstenTLooks[] = {
    {Rgb{132,134,139},Rgb{200,202,207},Rgb{86,88,93},Rgb{182,184,190},Rgb{30,32,36},Rgb{42,44,50}},    // T: dark silver
    {Rgb{184,187,192},Rgb{238,240,244},Rgb{128,131,137},Rgb{210,213,218},Rgb{42,44,49},Rgb{46,48,54}}, // T2: light silver
};

// Palm Tungsten T and T2: the slider as one moulded piece, lit from above. A fine seam and lit lip
// along its top, a satin face down to a crease that bows a little lower in the middle, then the
// underside rolling away to a gently curved lower edge with rounded corners, a thin side face
// either side. App keys are rounded squares in dark grooves; the five-way a dark round well, a
// convex silver ring and a domed centre button in a thin groove.
void paintTungstenTControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                            const TungstenTLook& look) {
    const float W=width,H=profile.height,a=W*0.5f;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    // An outline with straight sides inset by side, a lower edge bowing from low at the corners
    // to bottom in the middle, and rounded lower corners of radius r; negative inside.
    auto outline=[&](float x,float y,float side,float bottom,float bow,float r) {
        const float u=(x-a)/a,dx=std::fabs(x-a)-(a-side),dy=y-(bottom-bow*u*u);
        const float p=dx+r,q=dy+r;
        return p>0 && q>0 ? std::hypot(p,q)-r : std::max(dx,dy);
    };
    auto body=[&](float x,float y) {return outline(x,y,0,H,4,16);};
    auto face=[&](float x,float y) {return outline(x,y,2.5f,H-14,3,13);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        const float f=face(x,y),t=std::fabs(x-a)/a;
        // Face: lit along the top, darkening a little towards the crease and the sides.
        Rgb c=mix(look.body*1.07f,look.body*0.9f,std::pow(clamp01(y/(H-12)),1.2f));
        c=c+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        c=c*(1-0.08f*t*t);
        // Underside and side faces: darker, falling away towards the outline.
        const Rgb under=mix(look.under*1.08f,look.under*0.7f,clamp01(1+body(x,y)/12));
        return mix(c,under,clamp01(0.5f+f*canvas.s));
    });
    // Lit line along the crease and up the side faces, fading up the sides; the lower edge's dark turn.
    canvas.paint(0,H*0.5f,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(face(x,y)-0.7f)-0.45f)*0.45f*clamp01((y-H*0.55f)/30);
    },[&](float,float,Rgb) {return look.rim;});
    canvas.paint(0,H*0.5f,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(body(x,y)+0.6f)-0.5f)*0.6f;
    },[&](float,float,Rgb) {return look.under*0.5f;});
    // The top: a fine dark seam, the slider's lit lip and a soft shade under it.
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(y-0.9f);},[](float,float,Rgb) {return Rgb{34,36,40};});
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(std::fabs(y-1.9f)-0.6f)*0.85f;},
                 [&](float,float,Rgb) {return look.rim;});
    canvas.paint(0,2,W,8,[&](float,float y) {return 0.12f*clamp01(1-std::fabs(y-3.6f)/2.4f);},
                 [](float,float,Rgb) {return Rgb{20,22,26};});

    const SilverKeyLook keys{look.groove,look.cap*1.1f,look.cap*0.84f,Rgb{10,10,11},look.rim,look.ink,look.ink*0.85f,
                             1.9f,0.74f,0.2f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(deviceNavigatorButton(profile,button))continue;
        SDL_Rect key=button.bounds;
        key.x+=ox+2;key.y+=2;key.w-=4;key.h-=4;
        paintSilverKey(canvas,key,deviceButtonCorner(profile,button)-2,down(button.key),button.icon,1.05f,keys);
    }

    // Five-way: well, ring and centre in strip units round the navigator's centre.
    SDL_Rect nav=profile.navigator;nav.x+=ox;
    const float cx=nav.x+nav.w*0.5f,cy=nav.y+nav.h*0.5f,R=nav.w*0.5f;
    const float ringOuter=R-2.5f,ringInner=profile.select.w*0.5f+1.4f,capR=profile.select.w*0.5f;
    auto dist=[&](float x,float y) {return std::hypot(x-cx,y-cy);};
    const float x0=cx-R-3,y0=cy-R-3,x1=cx+R+3,y1=cy+R+4;
    // Lit lip of the body round the well, strongest underneath, then the well.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dist(x,y)-R-0.6f)-0.6f)*clamp01(0.15f+0.85f*(y-nav.y)/nav.h);
    },[&](float,float,Rgb) {return look.rim;});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dist(x,y)-R);},[&](float,float y,Rgb) {
        return mix(look.groove,look.groove*1.5f,clamp01((y-nav.y)/nav.h));
    });
    // The ring: a low convex band lit from above, so its outer slope is bright at the top and its
    // inner slope at the bottom; held directions darken their quarter.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        const float d=dist(x,y);
        return canvas.edge(d-ringOuter)*canvas.edge(ringInner-d);
    },[&](float x,float y,Rgb) {
        const float d=std::max(0.01f,dist(x,y)),ny=(y-cy)/d;
        const float mid=(ringOuter+ringInner)*0.5f,half=(ringOuter-ringInner)*0.5f;
        const float slope=(d-mid)/half;
        Rgb c=mix(look.cap*1.08f,look.cap*0.86f,clamp01((y-nav.y)/nav.h));
        c=c*(1-0.22f*slope*ny);
        // Rolling off at both edges.
        c=c*(1-0.28f*std::pow(clamp01(std::fabs(slope)),6.f));
        return c*(1-0.3f*navigatorHeld(nav,x,y,pressed));
    });
    // Faint marks on the ring's outer edge at the diagonals, between the directions.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        const float dx=x-cx,dy=y-cy,d=dist(x,y);
        const float across=std::fabs(std::fabs(dx)-std::fabs(dy))*0.7071f;
        return canvas.edge(across-0.35f)*canvas.edge(std::fabs(d-ringOuter+2.2f)-2.2f)*0.35f;
    },[&](float,float,Rgb) {return look.groove;});
    // Highlight along the ring's top outer edge.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dist(x,y)-ringOuter+1)-0.35f)*0.6f*clamp01((cy-y)/(R*0.6f))*
               (1-0.7f*navigatorHeld(nav,x,y,pressed));
    },[](float,float,Rgb) {return Rgb{252,253,255};});
    // Centre button: a thin dark groove and a domed cap that sinks and darkens when held.
    const bool held=down(keyIdSelect);
    const float sink=held ? 0.7f : 0;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dist(x,y)-ringInner);},
                 [&](float,float,Rgb) {return look.groove*1.2f;});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dist(x,y-sink)-capR+0.3f);},[&](float x,float y,Rgb) {
        const float rx=(x-cx)/capR,ry=(y-cy-sink+capR*0.25f)/capR;
        Rgb c=mix(look.cap*1.1f,look.cap*0.82f,clamp01((y-cy-sink+capR)/(2*capR)));
        c=c*(1+0.14f*(0.4f-clamp01(rx*rx+ry*ry)));
        c=mix(c*0.75f,c,clamp01((capR-dist(x,y-sink))/2));
        return held ? c*0.72f : c;
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dist(x,y-sink)-capR+1.1f)-0.35f)*(held?0.15f:0.55f)*clamp01((cy-y)/(capR*0.7f));
    },[](float,float,Rgb) {return Rgb{252,253,255};});
}

// Palm Tungsten E: one slate body lit from above. The upper face runs down from the silkscreen to
// a seam at tungstenECrease that stops at the five-way; below it the lower piece, its top edge
// lit, its face falling away into the underside and a lower edge bowing down into big rounded
// corners. Light grey app keys in dark grooves either side of a wide rounded chrome five-way
// with a darker inner face and a grey pill select key.
void paintTungstenEControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float W=width,H=profile.height,a=W*0.5f,crease=tungstenECrease;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    // Straight sides inset by side, a lower edge bowing from low at the corners to bottom in the
    // middle and rounded lower corners of radius r; negative inside.
    auto outline=[&](float x,float y,float side,float bottom,float bow,float r) {
        const float u=(x-a)/a,dx=std::fabs(x-a)-(a-side),dy=y-(bottom-bow*u*u);
        const float p=dx+r,q=dy+r;
        return p>0 && q>0 ? std::hypot(p,q)-r : std::max(dx,dy);
    };
    auto body=[&](float x,float y) {return outline(x,y,0,H,7,30);};
    auto face=[&](float x,float y) {return outline(x,y,2,H-26,6,26);};
    SDL_Rect nav=profile.navigator;nav.x+=ox;
    auto dn=[&](float x,float y) {return deviceNavigatorDistance(profile,nav,x,y);};
    const Rgb slate{98,103,114},under{62,66,74};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        const float t=std::fabs(x-a)/a;
        // The upper face darkens a little down to the seam; the lower piece starts lit again.
        Rgb c=y<crease ? mix(slate*1.06f,slate*0.95f,y/crease)
                       : mix(slate*1.1f,slate*0.94f,clamp01((y-crease)/(H-26-crease)));
        c=c+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        c=c*(1-0.1f*t*t);
        const Rgb u=mix(under*1.1f,under*0.7f,clamp01(1+body(x,y)/14));
        return mix(c,u,clamp01(0.5f+face(x,y)*canvas.s/2));
    });
    // Lit line where the lower piece's face turns under, the lower edge's dark turn.
    canvas.paint(0,crease,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(face(x,y)-0.6f)-0.45f)*0.4f*clamp01((y-crease-20)/20);
    },[](float,float,Rgb) {return Rgb{176,182,194};});
    canvas.paint(0,H*0.5f,W,H,[&](float x,float y) {return canvas.edge(std::fabs(body(x,y)+0.6f)-0.5f)*0.6f;},
                 [&](float,float,Rgb) {return under*0.5f;});
    // The silkscreen's lower edge and a soft shade under it.
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(y-0.9f);},[](float,float,Rgb) {return Rgb{30,32,37};});
    canvas.paint(0,1,W,6,[&](float,float y) {return 0.14f*clamp01(1-std::fabs(y-2.4f)/2);},
                 [](float,float,Rgb) {return Rgb{20,22,26};});
    // The seam: a dark line over the lower piece's lit top edge, stopping at the five-way.
    canvas.paint(0,crease-2,W,crease+3,[&](float x,float y) {
        return canvas.edge(std::fabs(y-crease+0.2f)-0.5f)*0.8f*clamp01(dn(x,y)-1);
    },[](float,float,Rgb) {return Rgb{34,36,42};});
    canvas.paint(0,crease-1,W,crease+4,[&](float x,float y) {
        return canvas.edge(std::fabs(y-crease-1.2f)-0.5f)*0.7f*clamp01(dn(x,y)-1);
    },[](float,float,Rgb) {return Rgb{176,182,194};});

    const SilverKeyLook keys{Rgb{36,39,46},Rgb{212,215,220},Rgb{166,170,178},Rgb{10,10,11},Rgb{150,156,168},
                             Rgb{40,43,50},Rgb{34,36,42},1.9f,0.72f,0.16f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(deviceNavigatorButton(profile,button))continue;
        SDL_Rect key=button.bounds;
        key.x+=ox+2;key.y+=2;key.w-=4;key.h-=4;
        paintSilverKey(canvas,key,deviceButtonCorner(profile,button)-2,down(button.key),button.icon,1.05f,keys);
    }
    // Chrome five-way: a wide bright rim round a darker face dished down to the pill.
    paintNavigator(canvas,profile,ox,pressed,{Rgb{36,38,44},Rgb{252,253,255},Rgb{170,175,184},Rgb{112,117,126},
                                              Rgb{176,181,190},Rgb{255,255,255},9,0.4f,0.2f,0.7f,
                                              Rgb{46,49,56},Rgb{196,200,206},Rgb{148,152,160},Rgb{255,255,255}});
}

// Palm Zire 21: a white body with big rounded lower corners. One grey capsule in a dark outline
// holds Date Book and Address printed on its ends and, between seams in its lighter middle, the
// raised Up and Down tabs; the white power key stands left of it with a grey line where the
// charge light shows through. Each end of the capsule darkens when held.
void paintZire21Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const Rgb white{234,234,231};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float side=(x-W*0.5f)/(W*0.5f);
        return mix(white*1.03f,white*0.93f,std::pow(y/H,1.3f))*(1-0.06f*side*side)+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
    });
    // The silkscreen's lower edge.
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-0.8f)*0.7f;},[](float,float,Rgb) {return Rgb{120,124,122};});
    paintSmoothFoot(canvas,W,H-60,H,8,40,8,Rgb{255,255,255},0.5f);

    const DeviceButton* ends[2]{};
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdHard1)ends[0]=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdHard2)ends[1]=&profile.buttons[i];
    }
    SDL_Rect pod=zire21Pod;pod.x+=ox;
    const float pc=ends[0] ? ends[0]->corner : 18;
    auto dp=[&](float x,float y) {return deviceRoundedDistance(pod,pc,x,y);};
    // Soft shadow under the capsule, then the capsule in its dark outline.
    canvas.paint(pod.x-4,pod.y-2,pod.x+pod.w+4,pod.y+pod.h+6,[&](float x,float y) {return clamp01((2.5f-dp(x,y-2))/5)*0.3f;},
                 [](float,float,Rgb) {return Rgb{60,62,64};});
    const SilverKeyLook capsule{Rgb{46,48,50},Rgb{168,170,170},Rgb{132,134,134},Rgb{8,8,8},Rgb{255,255,255},
                                Rgb{38,40,42},Rgb{30,31,33},1.6f,0.72f,0.1f};
    paintSilverKey(canvas,pod,pc,false,DeviceControlIcon::calendar,1,capsule,false);
    // The lighter middle between two seams bowing out round the tabs.
    const float mx=pod.x+pod.w*0.5f,my=pod.y+pod.h*0.5f;
    auto seam=[&](float x,float y) {
        const float v=(y-my)/(pod.h*0.5f),bulge=27+3*(1-v*v);
        return std::fabs(x-mx)-bulge;
    };
    canvas.paint(mx-34,pod.y,mx+34,pod.y+pod.h,[&](float x,float y) {
        return canvas.edge(seam(x,y))*canvas.edge(dp(x,y)+0.3f);
    },[&](float,float y,Rgb) {return mix(Rgb{196,198,198},Rgb{166,168,168},clamp01((y-pod.y)/pod.h));});
    canvas.paint(mx-34,pod.y,mx+34,pod.y+pod.h,[&](float x,float y) {
        return canvas.edge(std::fabs(seam(x,y))-0.6f)*canvas.edge(dp(x,y)+0.3f);
    },[](float,float,Rgb) {return Rgb{58,60,62};});
    for(const auto* k:ends) {
        if(!k)continue;
        SDL_Rect r=k->bounds;r.x+=ox;
        const bool held=down(k->key);
        const bool left=k==ends[0];
        if(held) {
            // The end tips in: darker, with a shadow under its top edge.
            canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
                const float d=dp(x,y);
                if(d>-0.3f || seam(x,y)<0.6f)return 0.f;
                return 0.3f+0.3f*clamp01(dp(x,y-4)/4+1);
            },[](float,float,Rgb) {return Rgb{40,42,44};});
        }
        const float cx=left ? r.x+r.w*0.46f : r.x+r.w*0.54f,cy=r.y+r.h*0.5f+(held ? 0.7f : 0);
        const Rgb ink=held ? capsule.inkHeld : capsule.ink;
        canvas.paint(cx-14,cy-14,cx+14,cy+14,[&](float x,float y) {
            return canvas.edge(iconDistance(k->icon,(x-cx)/1.2f,(y-cy)/1.2f)*1.2f-0.7f);
        },[&](float,float,Rgb) {return ink;});
    }
    // The raised Up and Down tabs, and the power key.
    const SilverKeyLook tab{Rgb{56,58,60},Rgb{226,228,228},Rgb{184,186,186},Rgb{10,10,10},Rgb{240,240,240},
                            Rgb{40,42,44},Rgb{30,31,33},1.3f,0.72f,0.12f};
    const SilverKeyLook power{Rgb{150,152,152},Rgb{252,252,250},Rgb{222,224,222},Rgb{4,4,4},Rgb{255,255,255},
                              Rgb{40,42,44},Rgb{30,31,33},1.3f,0.8f,0.1f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key!=keyIdUp && b.key!=keyIdDown && b.key!=keyIdPower)continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        const bool held=down(b.key);
        paintSilverKey(canvas,r,deviceButtonCorner(profile,b),held,b.icon,1,b.key==keyIdPower ? power : tab,false);
        if(b.key==keyIdPower) {
            const float x=r.x+r.w*0.5f,y=r.y+r.h*0.5f+(held ? 0.7f : 0);
            canvas.paint(x-3,y-10,x+3,y+10,[&](float px,float py) {
                return canvas.edge(segment(px,py,x,y-6,x,y+6)-1.4f);
            },[&](float,float,Rgb) {return held ? Rgb{120,124,124} : Rgb{150,154,154};});
        }
    }
}

// Palm Zire 71: a metallic blue face. A raised band, its upper edge rising and its lower edge
// dipping round the middle, holds four silver app keys in dark grooves and the small silver
// five-way knob in a round dish; held directions darken their side of the dish. Under the face a
// silver lip, and with the slider open the silver base below it.
void paintZire71Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                         const DeviceControlView& view) {
    const float W=width,H=deviceControlsUnits(profile,view),cx=W*0.5f;
    const float faceBottom=profile.height-profile.sliderHeight-9;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const Rgb blue{60,100,170},silver{200,204,210};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    // The silver lip, or the whole base with the slider open: rounded lower corners rolling under.
    const SDL_Rect base{0,int(faceBottom)-30,int(W),int(H-2-(faceBottom-30))};
    auto db=[&](float x,float y) {return deviceRoundedDistance(base,14,x,y);};
    canvas.paint(0,faceBottom-30,W,H,[&](float x,float y) {return canvas.edge(db(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(silver*1.04f,silver*0.84f,clamp01((y-faceBottom)/std::max(8.f,H-faceBottom)));
        c=c+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        return c*(1-0.4f*std::pow(clamp01(1+db(x,y)/5),2.f));
    });
    // The face: straight sides, rounded lower corners and a lower edge bowing a little.
    auto face=[&](float x,float y) {
        const float u=(x-cx)/cx,dx=std::fabs(x-cx)-cx,dy=y-(faceBottom-2*u*u),r=18;
        const float p=dx+r,q=dy+r;
        return p>0 && q>0 ? std::hypot(p,q)-r : std::max(dx,dy);
    };
    // Its shadow on the silver, then the face, rolling under along its lower edge.
    canvas.paint(0,faceBottom-20,W,faceBottom+4,[&](float x,float y) {return clamp01((2-face(x,y-2.2f))/4)*0.5f;},
                 [](float,float,Rgb) {return Rgb{20,24,32};});
    canvas.paint(0,0,W,faceBottom+1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        const float t=std::fabs(x-cx)/cx;
        Rgb c=mix(blue*1.12f,blue*0.9f,clamp01(y/faceBottom));
        c=c+Rgb{2,3,4}*speckle(x,y);
        c=c*(1-0.14f*t*t);
        return c*(1-0.5f*std::pow(clamp01(1+face(x,y)/7),2.f));
    });
    canvas.paint(0,faceBottom-12,W,faceBottom+1,[&](float x,float y) {return canvas.edge(std::fabs(face(x,y)+5)-0.4f)*0.35f;},
                 [](float,float,Rgb) {return Rgb{170,196,236};});
    // The silkscreen's lower edge.
    canvas.paint(0,0,W,5,[&](float,float y) {return canvas.edge(y-0.9f);},[](float,float,Rgb) {return Rgb{20,28,44};});
    // The raised band: the same blue, lit along its top edge and shaded under its lower one.
    auto g=[&](float x) {return std::exp(-std::pow((x-cx)/40,2.f));};
    auto top=[&](float x) {return 31-8*g(x);};
    auto bottom=[&](float x) {return 71+10*g(x);};
    auto band=[&](float x,float y) {return std::max(top(x)-y,y-bottom(x));};
    canvas.paint(0,bottom(cx)-14,W,bottom(cx)+5,[&](float x,float y) {return clamp01((2.5f-band(x,y-2.5f))/4)*0.4f;},
                 [](float,float,Rgb) {return Rgb{14,20,34};});
    canvas.paint(0,top(cx)-2,W,bottom(cx)+2,[&](float x,float y) {return canvas.edge(band(x,y))*canvas.edge(face(x,y)+2);},
                 [&](float x,float y,Rgb) {
        const float t=std::fabs(x-cx)/cx,v=clamp01((y-top(x))/(bottom(x)-top(x)));
        Rgb c=mix(blue*1.18f,blue*0.98f,v)+Rgb{2,3,4}*speckle(x,y);
        return c*(1-0.14f*t*t);
    });
    canvas.paint(0,top(cx)-2,W,top(0)+2,[&](float x,float y) {
        return canvas.edge(std::fabs(y-top(x)-0.8f)-0.45f)*0.7f*canvas.edge(face(x,y)+3);
    },[](float,float,Rgb) {return Rgb{184,208,244};});
    canvas.paint(0,bottom(0)-2,W,bottom(cx)+2,[&](float x,float y) {
        return canvas.edge(std::fabs(y-bottom(x)+0.3f)-0.45f)*0.7f*canvas.edge(face(x,y)+3);
    },[](float,float,Rgb) {return Rgb{22,34,62};});

    const SilverKeyLook keys{Rgb{20,30,56},Rgb{230,232,236},Rgb{172,176,184},Rgb{10,10,12},Rgb{150,180,230},
                             Rgb{30,32,38},Rgb{24,26,30},1.5f,0.72f,0.1f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b) || !deviceControlShown(b,view))continue;
        SDL_Rect r=b.bounds;
        r.x+=ox+1;r.y+=1;r.w-=2;r.h-=2;
        const bool shutter=b.key==keyIdCapture;
        paintSilverKey(canvas,r,shutter ? r.h*0.5f : deviceButtonCorner(profile,r),down(b.key),b.icon,1.05f,keys,!shutter);
    }
    // The five-way: a round dish in the band, the small silver knob with a dimple in its middle.
    SDL_Rect nav=profile.navigator;nav.x+=ox;
    const float ncx=nav.x+nav.w*0.5f,ncy=nav.y+nav.h*0.5f,R=21,knob=9;
    const float x0=ncx-R-3,y0=ncy-R-3,x1=ncx+R+3,y1=ncy+R+4;
    auto dist=[&](float x,float y) {return std::hypot(x-ncx,y-ncy);};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dist(x,y)-R-0.6f)-0.6f)*clamp01(0.15f+0.85f*(y-nav.y)/nav.h);
    },[](float,float,Rgb) {return Rgb{184,208,244};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dist(x,y)-R);},[&](float x,float y,Rgb) {
        // Dished: the upper slope in shade, the lower one lit.
        const float d=dist(x,y),ny=(y-ncy)/std::max(1.f,d);
        Rgb c=blue*(0.95f+0.25f*ny*clamp01(d/R));
        return c*(1-0.3f*navigatorHeld(nav,x,y,pressed));
    });
    // The knob sinks and darkens when pressed.
    const bool held=down(keyIdSelect);
    const float kx=ncx,ky=ncy+(held ? 0.7f : 0);
    auto dk=[&](float x,float y) {return std::hypot(x-kx,y-ky);};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2-(dk(x,y-2)-knob))/4)*0.45f;},
                 [](float,float,Rgb) {return Rgb{10,14,24};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dk(x,y)-knob);},[&](float x,float y,Rgb) {
        const float rx=(x-kx)/knob,ry=(y-ky+knob*0.3f)/knob;
        Rgb c=mix(silver*1.12f,silver*0.8f,clamp01((y-ky+knob)/(2*knob)));
        c=c*(1+0.12f*(0.4f-clamp01(rx*rx+ry*ry)));
        c=mix(c*0.75f,c,clamp01((knob-dk(x,y))/2));
        // The dimple: shaded along its top, lit along its bottom.
        const float dd=dk(x,y);
        if(dd<3.4f)c=c*(1-0.18f*clamp01((ky-y)/3)+0.1f*clamp01((y-ky)/3));
        c=mix(c,c*0.7f,canvas.edge(std::fabs(dd-3.4f)-0.35f)*0.6f);
        return held ? c*0.72f : c;
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dk(x,y)-knob+1)-0.35f)*(held ? 0.15f : 0.55f)*clamp01((ky-y)/(knob*0.7f));
    },[](float,float,Rgb) {return Rgb{252,253,255};});
}

void paintVisorSilkscreen(Canvas& canvas, const DeviceSilkscreen& silk);

// The Palm III's Home glyph, in silkscreenDiscGlyph's units: a thick arrow sweeping up from the
// lower left and pointing to the upper right.
float applicationsArrow(float x, float y) {
    const float cx=6,cy=6,r=14,end=degrees(248);
    const float px=cx+r*std::cos(end),py=cy+r*std::sin(end),tx=-std::sin(end),ty=std::cos(end),nx=std::cos(end),ny=std::sin(end);
    const std::array<std::array<float,2>,3> head{{{px+11*tx,py+11*ty},{px+8*nx,py+8*ny},{px-8*nx,py-8*ny}}};
    return std::min(arc(x,y,cx,cy,r,degrees(158),degrees(246))-3,polygon(x,y,head));
}

// The Palm III's printed names under Home, Menu, Calc and Find.
const char* palmIIILabel(SilkscreenIcon icon) {
    switch(icon) {
        case SilkscreenIcon::home: return "APPLICATIONS";
        case SilkscreenIcon::menu: return "MENU";
        case SilkscreenIcon::calc: return "CALCULATOR";
        case SilkscreenIcon::find: return "FIND";
        default: return "";
    }
}

// Capitals set round the foot of a circle, reading left to right, their tops gap units from it.
void paintArcLabel(Canvas& canvas, const char* text, float cx, float cy, float gap, float k, Rgb ink) {
    const int n=int(std::strlen(text));
    if(!n)return;
    const float base=gap+7*k,step=6.2f*k/(gap+3.5f*k);
    auto at=[&](int i) {return degrees(90)+((n-1)*0.5f-i)*step;};
    canvas.paint(cx-base-4,cy-base-4,cx+base+4,cy+base+4,[&](float x,float y) {
        const float a=std::atan2(y-cy,x-cx);
        const int closest=int(std::lround((degrees(90)-a)/step+(n-1)*0.5f));
        float d=1e9f;
        for(int i=std::max(0,closest-1);i<=std::min(n-1,closest+1);++i) {
            const float t=at(i),bx=cx+base*std::cos(t),by=cy+base*std::sin(t);
            const float u=(x-bx)*std::sin(t)-(y-by)*std::cos(t),v=(x-bx)*std::cos(t)+(y-by)*std::sin(t);
            d=std::min(d,glyphDistance(text[i],u/k,v/k)*k);
        }
        return canvas.edge(d-0.5f);
    },[&](float,float,Rgb) {return ink;});
}

void paintSilkscreen(Canvas& canvas, const DeviceSilkscreen& silk) {
    if(silk.style==SilkscreenStyle::t415 || silk.style==SilkscreenStyle::clieMono)return paintT415Silkscreen(canvas,silk);
    if(silk.style==SilkscreenStyle::pilot || silk.style==SilkscreenStyle::pilotEarly)return paintPilotSilkscreen(canvas,silk);
    if(silk.style==SilkscreenStyle::visor || silk.style==SilkscreenStyle::visorPrism)return paintVisorSilkscreen(canvas,silk);
    const float W=silk.width,H=silk.height;
    // E2: dark grey print with light grey discs. Zire 72: a bluer grey with silver discs.
    // m515: light grey-green print with pale discs and one Graffiti box. IIIx: pale speckled
    // sage with dark discs and a narrower box. m125: pale grey-green with black discs, the m515's
    // box and corner glyphs, its labels set at a slant. V: greener, with the IIIx's box and the
    // m125's slanted labels. m500: the m515's layout printed light with dark discs. Every label is
    // small and set at a slant, abc falling to the right and 123 rising.
    // Acer s11: the m125's box and slanted labels in dark blue-grey on light silver, with its contrast
    // glyph and four plain discs where the ROM puts them.
    const bool acer=silk.style==SilkscreenStyle::acerS11;
    const bool iiix=silk.style==SilkscreenStyle::iiix,m125=silk.style==SilkscreenStyle::m125 || acer;
    // IIIc: printed light on a dark panel, with the IIIx's box and smaller discs.
    const bool v=silk.style==SilkscreenStyle::v,iiic=silk.style==SilkscreenStyle::iiic;
    const bool m500=silk.style==SilkscreenStyle::m500,m515=silk.style==SilkscreenStyle::m515 || m500;
    // Palm III: the IIIx's layout on a mint panel, with smaller discs each labelled round its foot.
    const bool palmIII=silk.style==SilkscreenStyle::iii;
    const bool palmZ22=silk.style==SilkscreenStyle::palmZ22;
    // Tungsten T: the E2's layout in light ink on a mid grey panel, with near-white discs; the lines
    // sit on the column edges and the clock and brightness glyphs just inside them.
    // Zire 21: the same layout printed dark on a pale grey-green panel, with dark discs and light glyphs.
    const bool zire21=silk.style==SilkscreenStyle::zire21;
    const bool tungsten=silk.style==SilkscreenStyle::tungstenT || zire21;
    const bool narrow=iiix || v || iiic || palmIII,slanted=m125 || v || iiix || iiic || m515 || palmIII;
    const bool iiixLabels=iiix || iiic || palmIII;
    const SilkscreenLook look=
        palmIII ? SilkscreenLook{Rgb{158,206,190},Rgb{146,194,178},Rgb{58,72,66},Rgb{30,44,40},
                                 Rgb{44,58,54},Rgb{22,32,30},Rgb{178,216,202},0.07f,0.8f,6,1.25f,0.85f} :
        iiic ? SilkscreenLook{Rgb{62,65,74},Rgb{54,57,66},Rgb{24,26,30},Rgb{196,200,208},
                              Rgb{214,218,224},Rgb{188,192,200},Rgb{44,47,56},0.07f,0.8f,12,1.25f,0.85f} :
        m500 ? SilkscreenLook{Rgb{184,192,182},Rgb{172,180,170},Rgb{70,74,68},Rgb{34,37,34},
                              Rgb{58,61,60},Rgb{30,32,32},Rgb{196,202,192},0.06f,1,2,1.4f,1} :
        v ? SilkscreenLook{Rgb{182,192,166},Rgb{170,180,154},Rgb{56,60,54},Rgb{26,28,25},
                           Rgb{42,45,41},Rgb{20,22,20},Rgb{188,198,176},0.06f,1,6,1.3f} :
        acer ? SilkscreenLook{Rgb{190,193,196},Rgb{178,181,185},Rgb{70,72,76},Rgb{44,50,60},
                              Rgb{70,76,86},Rgb{52,58,68},Rgb{204,208,214},0.06f,1,2,1.4f} :
        m125 ? SilkscreenLook{Rgb{178,186,178},Rgb{166,174,166},Rgb{56,60,57},Rgb{24,26,25},
                              Rgb{46,49,48},Rgb{20,22,21},Rgb{186,194,186},0.06f,1,2,1.4f} :
        iiix ? SilkscreenLook{Rgb{178,188,164},Rgb{166,176,152},Rgb{60,64,58},Rgb{34,37,34},
                              Rgb{58,62,60},Rgb{34,37,36},Rgb{188,198,176},0.07f,0.8f,6,1.25f,0.85f} :
        palmZ22 ? SilkscreenLook{Rgb{22,22,26},Rgb{17,17,20},Rgb{7,7,9},Rgb{192,194,196},
                                 {},{},Rgb{218,220,222},0.04f,0.7f,4,1.45f,1.15f} :
        zire21 ? SilkscreenLook{Rgb{198,204,198},Rgb{188,194,188},Rgb{92,96,92},Rgb{46,50,48},
                                Rgb{70,74,72},Rgb{44,48,46},Rgb{220,224,220},0.05f,0.6f,6,1.25f,1.1f} :
        tungsten ? SilkscreenLook{Rgb{94,96,100},Rgb{84,86,90},Rgb{34,35,38},Rgb{224,226,228},
                                  Rgb{236,237,238},Rgb{204,206,209},Rgb{66,68,73},0.05f,0.5f,6,1.25f,1.1f} :
        // Zire 31: a black panel printed light grey, with light grey discs and dark glyphs.
        silk.style==SilkscreenStyle::zire31 ? SilkscreenLook{Rgb{34,35,40},Rgb{22,23,27},Rgb{8,8,10},Rgb{176,180,188},
                                                             Rgb{204,207,212},Rgb{168,172,180},Rgb{30,32,38},0.06f,1,4,1.6f,1.3f} :
        silk.style==SilkscreenStyle::zire72 ? SilkscreenLook{Rgb{82,87,100},Rgb{74,79,92},Rgb{36,39,46},Rgb{178,183,194},
                                                             Rgb{196,200,208},Rgb{170,175,184},Rgb{50,54,64},0.08f,0.5f,4,1}
      : m515 ? SilkscreenLook{Rgb{132,139,128},Rgb{122,129,118},Rgb{70,74,68},Rgb{236,240,232},
                              Rgb{228,231,224},Rgb{204,208,200},Rgb{70,75,68},0.06f,1,2,1.4f,1}
      : SilkscreenLook{Rgb{68,72,76},Rgb{62,66,70},Rgb{38,40,43},Rgb{158,162,165},
                       Rgb{172,175,177},Rgb{156,159,161},Rgb{72,76,80},0.06f,0.45f,4,1};
    const bool oneBox=m515 || narrow || m125;
    const Rgb ink=look.ink;
    // Printed panel over the digitizer.
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(look.panelTop,look.panelBottom,y/H);
        if(iiix || iiic || slanted)c=c+Rgb{12,12,12}*(iiix || palmIII ? 1 : 0.5f)*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-look.vignette*t*t);
    });
    canvas.paint(0,0,W,1.5f*silk.unit,[&](float,float y) {return canvas.edge(y-0.6f*silk.unit);},[&](float,float,Rgb) {return look.edge;});
    // Graffiti box, the printed bounds of the letter and number areas.
    // Box lines on odd units sit on LCD pixel centres at 2 units per pixel.
    const float inset=narrow ? -7 : 5;
    const float bx0=silk.letters.x-inset,bx1=silk.numbers.x+silk.numbers.w+inset,by0=3,by1=H-3,bc=narrow ? 6 : 9;
    if(oneBox) {
        // One rounded box with triangles at the top and bottom marking the split.
        const SDL_Rect frame{int(bx0),int(by0),int(bx1-bx0),int(by1-by0)};
        const float split=silk.numbers.x;
        const std::array<std::array<float,2>,3> top{{{split-4.5f,by0},{split+4.5f,by0},{split,by0+6}}};
        const std::array<std::array<float,2>,3> bottom{{{split-4.5f,by1},{split+4.5f,by1},{split,by1-6}}};
        canvas.paint(0,0,W,H,[&](float x,float y) {
            return canvas.edge(std::min({std::fabs(deviceRoundedDistance(frame,bc,x,y))-look.line,
                                         polygon(x,y,top),polygon(x,y,bottom)}));
        },[&](float,float,Rgb) {return ink;});
    } else {
        // Thin lines between the button columns and the Graffiti areas, and ticks splitting
        // letters from numbers at the top and bottom.
        auto lines=[&](float x,float y) {
            // Lines sit on LCD pixel centres so they stay sharp at normal size.
            const float split=silk.numbers.x+0.5f;
            const float tick=std::min(box(x,y,split-look.line,0,split+look.line,13),box(x,y,split-look.line,H-15,split+look.line,H));
            const float left=silk.letters.x-(palmZ22 ? 0.5f : tungsten ? -0.5f : 5.5f);
            const float right=silk.numbers.x+silk.numbers.w+(palmZ22 ? 0.5f : tungsten ? -0.5f : 7.5f);
            return std::min({tick,std::fabs(x-left)-look.line,std::fabs(x-right)-look.line});
        };
        canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(lines(x,y));},[&](float,float,Rgb) {return ink;});
    }
    const float k=look.mark;
    for(size_t i=0;i<silk.count;++i) {
        const auto& button=silk.buttons[i];
        SDL_Rect r=button.bounds;
        r.h=std::min(r.y+r.h,silk.height)-r.y;
        const float cx=r.x+r.w*0.5f;
        switch(button.icon) {
            case SilkscreenIcon::clock:
            case SilkscreenIcon::brightness:
            case SilkscreenIcon::contrast: {
                // Small glyph near the top of its rectangle; inside the box's corners on the m515.
                const float gx=acer ? cx : oneBox ? (button.icon==SilkscreenIcon::clock ? bx0+9 : bx1-9)
                             : tungsten ? (button.icon==SilkscreenIcon::clock ? silk.letters.x+10.f
                                                                                : silk.numbers.x+silk.numbers.w-10.f) : cx;
                const float cy=acer ? r.y+r.h*0.5f : oneBox ? by0+9 : r.y+7;
                canvas.paint(gx-8*k,cy-8*k,gx+8*k,cy+8*k,[&](float x,float y) {
                    x=(x-gx)/k;y=(y-cy)/k;
                    float d;
                    if(button.icon==SilkscreenIcon::clock) {
                        d=std::min({ring(x,y,0,0,4.4f),segment(x,y,0,0,0,-2.8f),segment(x,y,0,0,2,0.9f)});
                    } else if(button.icon==SilkscreenIcon::contrast) {
                        // A circle, its right half filled.
                        d=ring(x,y,0,0,4.4f);
                        if(x>0)d=std::min(d,std::hypot(x,y)-4.4f);
                        d=std::min(d,std::max(std::fabs(x)-0.2f,std::hypot(x,y)-4.4f));
                    } else {
                        d=ring(x,y,0,0,2.1f);
                        for(int n=0;n<8;++n)d=std::min(d,std::hypot(x-4.6f*std::cos(degrees(45*n)),y-4.6f*std::sin(degrees(45*n)))-0.3f);
                    }
                    return canvas.edge(d*k-0.5f*k);
                },[&](float,float,Rgb) {return ink;});
                break;
            }
            case SilkscreenIcon::letters:
            case SilkscreenIcon::numbers: {
                const bool letters=button.icon==SilkscreenIcon::letters;
                const char* text=letters ? (oneBox ? "abc" : "ABC") : "123";
                // Set in the box's lower corners, each with a dot; the IIIx's a little smaller,
                // with the dot below the first character.
                const float lk=look.label>0 ? look.label : k;
                const float tx=oneBox ? (letters ? bx0+(iiixLabels ? 15 : m515 ? 16 : 19) : bx1-(iiixLabels ? 15 : m515 ? 16 : 19)) : cx;
                const float base=oneBox ? by1-(iiixLabels ? 7 : slanted ? 9 : 6) : r.y+r.h-6;
                const float slant=slanted ? degrees(letters ? 24 : -24) : 0,cs=std::cos(slant),sn=std::sin(slant);
                canvas.paint(tx-14*lk,base-12*lk,tx+14*lk,base+6*lk,[&](float x,float y) {
                    const float u=(x-tx)*cs+(y-base)*sn,v=-(x-tx)*sn+(y-base)*cs;
                    return canvas.edge(textDistance(text,u/lk,v/lk)*lk-0.75f*lk);
                },[&](float,float,Rgb) {return ink;});
                if(oneBox) {
                    const float dx=letters ? bx0+(iiixLabels ? 7 : 6) : bx1-(iiixLabels ? 7 : 6),dy=by1-(iiixLabels ? 4.5f : slanted ? 5 : 6);
                    canvas.paint(dx-3,dy-3,dx+3,dy+3,[&](float x,float y) {return canvas.edge(std::hypot(x-dx,y-dy)-1.8f);},
                                 [&](float,float,Rgb) {return ink;});
                }
                break;
            }
            default: {
                // Lighter disc with a dark glyph, centred on the reachable rectangle; on the Palm III
                // a smaller one set a little high, its label round its foot.
                const float cy=r.y+r.h*0.5f-(palmIII ? 2.5f : 0),R=palmIII ? 17 : std::min(r.w,r.h)*0.5f-look.discInset;
                if(!palmZ22) {
                    canvas.paint(cx-R-1,cy-R-1,cx+R+1,cy+R+1,[&](float x,float y) {
                        return canvas.edge(std::hypot(x-cx,y-cy)-R);
                    },[&](float x,float y,Rgb) {
                        return mix(look.discTop,look.discBottom,clamp01((y-cy+R)/(2*R)))*(1-0.04f*clamp01((x-cx)/R));
                    });
                }
                const bool arrow=palmIII && button.icon==SilkscreenIcon::home;
                canvas.paint(cx-R,cy-R,cx+R,cy+R,[&](float x,float y) {
                    x=(x-cx)*19/R;y=(y-cy)*19/R;
                    return canvas.edge((arrow ? applicationsArrow(x,y) : silkscreenDiscGlyph(button.icon,x,y))*R/19);
                },[&](float,float,Rgb) {return look.glyph;});
                if(palmIII)paintArcLabel(canvas,palmIIILabel(button.icon),cx,cy,R+1.6f,0.62f,ink);
            }
        }
    }
}

// T415 silkscreen, one unit per LCD pixel: a black panel with Home, Menu, Calc and Find as pale
// tiles with the glyphs in dark lines, a thin light Graffiti box with the split marked top and
// bottom, a small light a and 1 in the box's lower corners and the contrast mark in the bottom
// left corner.
void paintT415Silkscreen(Canvas& canvas, const DeviceSilkscreen& silk) {
    const float W=silk.width,H=silk.height;
    // S300, S320 and S360: the same print in reverse, dark on the pale grey-green glass with dark
    // tiles and light glyphs, at 2 units per LCD pixel, so every fixed size is scaled by s.
    const bool mono=silk.style==SilkscreenStyle::clieMono;
    const float s=float(silk.unit);
    const Rgb panelTop=mono ? Rgb{188,198,182} : Rgb{26,27,30},panelBottom=mono ? Rgb{176,186,170} : Rgb{16,17,19};
    const Rgb ink=mono ? Rgb{206,210,214} : Rgb{34,40,46},print=mono ? Rgb{46,50,56} : Rgb{196,200,204};
    const Rgb tileTop=mono ? Rgb{78,82,90} : Rgb{170,180,186},tileBottom=mono ? Rgb{60,64,72} : Rgb{156,166,172};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return mix(panelTop,panelBottom,y/H)*(1-0.05f*t*t);
    });
    // The LCD bezel's lower edge: a dark line, then a faint lip.
    canvas.paint(0,0,W,1.5f*s,[&](float,float y) {return canvas.edge(y-0.6f*s);},[](float,float,Rgb) {return Rgb{6,6,7};});
    canvas.paint(0,s,W,3.5f*s,[&](float,float y) {return canvas.edge(std::fabs(y-2.2f*s)-0.5f*s)*0.8f;},
                 [&](float,float,Rgb) {return mono ? Rgb{150,153,156} : Rgb{86,88,94};});
    // The Graffiti box round both areas, with small triangles at the split.
    const float bx0=silk.letters.x,bx1=silk.numbers.x+silk.numbers.w,by0=silk.letters.y-2*s,by1=H-4*s;
    const SDL_Rect frame{int(bx0),int(by0),int(bx1-bx0),int(by1-by0)};
    const float split=silk.numbers.x;
    const std::array<std::array<float,2>,3> top{{{split-4*s,by0},{split+4*s,by0},{split,by0+5*s}}};
    const std::array<std::array<float,2>,3> bottom{{{split-4*s,by1},{split+4*s,by1},{split,by1-5*s}}};
    if(silk.filledGraffiti) {
        // A smoky grey pane, lighter at the top and towards the right as the glass catches the light.
        canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(frame,5,x,y));},
                     [&](float x,float y,Rgb) {
            const float u=clamp01((x-bx0)/(bx1-bx0)),v=clamp01((y-by0)/(by1-by0));
            return mix(Rgb{46,48,54},Rgb{32,34,38},v)*(0.9f+0.15f*u)+Rgb{2,2,2}*speckle(x,y);
        });
    }
    canvas.paint(0,0,W,H,[&](float x,float y) {
        return canvas.edge(std::min({std::fabs(deviceRoundedDistance(frame,5*s,x,y))-0.6f*s,polygon(x,y,top),polygon(x,y,bottom)}));
    },[&](float,float,Rgb) {return print;});
    for(size_t i=0;i<silk.count;++i) {
        const auto& button=silk.buttons[i];
        SDL_Rect r=button.bounds;
        r.h=std::min(r.y+r.h,silk.height)-r.y;
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f;
        switch(button.icon) {
            case SilkscreenIcon::letters:
            case SilkscreenIcon::numbers: {
                // Kept inside the box; the ROM's 123 area runs past its right edge.
                const bool letters=button.icon==SilkscreenIcon::letters;
                const char* text=letters ? "a" : "1";
                const float k=s,base=by1-3*s;
                const float cx=letters ? bx0+7*s : bx1-7*s;
                canvas.paint(cx-14*k,base-10*k,cx+14*k,base+4*k,[&](float x,float y) {
                    return canvas.edge(textDistance(text,(x-cx)/k,(y-base)/k)*k-0.6f*k);
                },[&](float,float,Rgb) {return print;});
                break;
            }
            case SilkscreenIcon::contrast:
            case SilkscreenIcon::brightness: {
                // A small circle, its right half filled, a little in from the panel's left edge or in its
                // spot's middle, and low in its spot so it clears the Menu tile above.
                const float gx=std::max(7*s,cx),gy=std::max(cy,r.y+r.h-4.5f*s);
                canvas.paint(gx-5*s,gy-5*s,gx+5*s,gy+5*s,[&](float x,float y) {
                    x=(x-gx)/s;y=(y-gy)/s;
                    float d=std::fabs(std::hypot(x,y)-3.2f)-0.5f;
                    if(x>0)d=std::min(d,std::hypot(x,y)-3.2f);
                    return canvas.edge(d*s);
                },[&](float,float,Rgb) {return print;});
                break;
            }
            default: {
                // A pale tile with a dark glyph: Home and Find in outline,
                // Calc as four signs split by a cross.
                const float R=std::min(r.w,r.h)*0.5f-1.5f*s;
                const SDL_Rect tile{int(std::lround(cx-R)),int(std::lround(cy-R)),int(std::lround(2*R)),int(std::lround(2*R))};
                canvas.paint(cx-R-1,cy-R-1,cx+R+1,cy+R+1,[&](float x,float y) {
                    return canvas.edge(deviceRoundedDistance(tile,2.5f*s,x,y));
                },[&](float,float y,Rgb) {return mix(tileTop,tileBottom,clamp01((y-cy+R)/(2*R)));});
                const float g=R*1.05f;
                canvas.paint(cx-R,cy-R,cx+R,cy+R,[&](float x,float y) {
                    const float u=(x-cx)*19/g,v=(y-cy)*19/g;
                    float d;
                    if(button.icon==SilkscreenIcon::calc) {
                        const float a=7.5f;
                        d=std::min({std::max(std::fabs(u)-0.6f,std::fabs(v)-16.f),std::max(std::fabs(v)-0.6f,std::fabs(u)-16.f),
                                    segment(u,v,-a-4,-a,-a+4,-a)-1.4f,segment(u,v,-a,-a-4,-a,-a+4)-1.4f,
                                    segment(u,v,a-4,-a,a+4,-a)-1.4f,std::hypot(u-a,v+a-3.4f)-1.5f,std::hypot(u-a,v+a+3.4f)-1.5f,
                                    segment(u,v,-a-3,a-3,-a+3,a+3)-1.4f,segment(u,v,-a-3,a+3,-a+3,a-3)-1.4f,
                                    segment(u,v,a-4,a,a+4,a)-1.4f});
                    } else {
                        d=silkscreenDiscGlyph(button.icon,u,v);
                        if(button.icon!=SilkscreenIcon::menu)d=std::fabs(d)-1.2f;
                    }
                    return canvas.edge(d*g/19);
                },[&](float,float,Rgb) {return ink;});
            }
        }
    }
}

// Stroke font for the TG50 keyboard: a squared-off face with cut corners. Each glyph is
// polylines split by '|', points "x,y" on a cell 4 wide with capitals from y 0 to the baseline
// at 6; lowercase is 4 high and descenders reach 8.
const char* tg50GlyphStrokes(char c) {
    switch(c) {
        case 'A': return "0,6 0,1 1,0 3,0 4,1 4,6|0,3.5 4,3.5";
        case 'B': return "0,3 3,3 4,4 4,5 3,6 0,6 0,0 3,0 4,1 4,2 3,3";
        case 'C': return "4,0 1,0 0,1 0,5 1,6 4,6";
        case 'D': return "0,0 3,0 4,1 4,5 3,6 0,6 0,0";
        case 'E': return "4,0 0,0 0,6 4,6|0,3 3,3";
        case 'F': return "4,0 0,0 0,6|0,3 3,3";
        case 'G': return "4,1 3,0 1,0 0,1 0,5 1,6 3,6 4,5 4,3.4 2.2,3.4";
        case 'H': return "0,0 0,6|4,0 4,6|0,3 4,3";
        case 'I': return "0.8,0 3.2,0|2,0 2,6|0.8,6 3.2,6";
        case 'J': return "4,0 4,5 3,6 1,6 0,5";
        case 'K': return "0,0 0,6|0,3.6 4,0|1.5,2.3 4,6";
        case 'L': return "0,0 0,6 4,6";
        case 'M': return "0,6 0,0 2,3 4,0 4,6";
        case 'N': return "0,6 0,0 4,6 4,0";
        case 'O': case '0': return "1,0 3,0 4,1 4,5 3,6 1,6 0,5 0,1 1,0";
        case 'P': return "0,6 0,0 3,0 4,1 4,2.4 3,3.4 0,3.4";
        case 'Q': return "1,0 3,0 4,1 4,5 3,6 1,6 0,5 0,1 1,0|2.6,4.6 4.2,6.2";
        case 'R': return "0,6 0,0 3,0 4,1 4,2.4 3,3.4 0,3.4|2.2,3.4 4,6";
        case 'S': return "4,1 3,0 1,0 0,1 0,2 1,3 3,3 4,4 4,5 3,6 1,6 0,5";
        case 'T': return "0,0 4,0|2,0 2,6";
        case 'U': return "0,0 0,5 1,6 3,6 4,5 4,0";
        case 'V': return "0,0 2,6 4,0";
        case 'W': return "0,0 1,6 2,2.6 3,6 4,0";
        case 'X': return "0,0 4,6|4,0 0,6";
        case 'Y': return "0,0 2,3 4,0|2,3 2,6";
        case 'Z': return "0,0 4,0 0,6 4,6";
        case '1': return "1,1 2,0 2,6";
        case '2': return "0,1 1,0 3,0 4,1 4,2.2 0,6 4,6";
        case '3': return "0,0 4,0 2,2.6 3,2.6 4,3.6 4,5 3,6 1,6 0,5";
        case '4': return "3,6 3,0 0,4 4,4";
        case '5': return "4,0 0,0 0,2.6 3,2.6 4,3.6 4,5 3,6 0,6";
        case '6': return "3.4,0 1,0 0,1 0,5 1,6 3,6 4,5 4,3.6 3,2.6 0,2.6";
        case '7': return "0,0 4,0 1.4,6";
        case '8': return "1,3 0,2 0,1 1,0 3,0 4,1 4,2 3,3 1,3 0,4 0,5 1,6 3,6 4,5 4,4 3,3";
        case '9': return "4,3.4 1,3.4 0,2.4 0,1 1,0 3,0 4,1 4,5 3,6 0.6,6";
        case 'a': return "0.4,2 3,2 3.6,2.6 3.6,6 1,6 0.4,5.4 0.4,4.6 1,4 3.6,4";
        case 'b': return "0.4,0 0.4,6 3,6 3.6,5.4 3.6,2.6 3,2 0.4,2";
        case 'c': return "3.6,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6";
        case 'e': return "0.4,4 3.6,4 3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6";
        case 'f': return "3.4,0 2.2,0 1.6,0.6 1.6,6|0.4,2 3,2";
        case 'g': return "3.6,6 1,6 0.4,5.4 0.4,2.6 1,2 3.6,2 3.6,7.4 3,8 0.6,8";
        case 'h': return "0.4,0 0.4,6|0.4,2 3,2 3.6,2.6 3.6,6";
        case 'i': return "2,2 2,6|2,0.4 2,0.6";
        case 'k': return "0.6,0 0.6,6|3.6,2 0.6,4.4|1.8,3.6 3.6,6";
        case 'l': return "1.6,0 1.6,5.4 2.2,6 2.8,6";
        case 'n': return "0.4,6 0.4,2 3,2 3.6,2.6 3.6,6";
        case 'o': return "1,2 3,2 3.6,2.6 3.6,5.4 3,6 1,6 0.4,5.4 0.4,2.6 1,2";
        case 'p': return "0.4,8 0.4,2 3,2 3.6,2.6 3.6,5.4 3,6 0.4,6";
        case 'r': return "0.4,6 0.4,2|0.4,3.2 1.6,2 3.4,2";
        case 's': return "3.6,2 1,2 0.4,2.6 0.4,3.4 1,4 3,4 3.6,4.6 3.6,5.4 3,6 0.4,6";
        case 't': return "1.6,0.4 1.6,5.4 2.2,6 3.2,6|0.4,2 3.2,2";
        case '#': return "1.4,0.6 1,5.4|3,0.6 2.6,5.4|0,2.2 4,2.2|0,3.8 4,3.8";
        // Latin-1 pound sign, written "\xa3" in legends.
        case '\xa3': return "3.6,1 3,0.4 2,0.4 1.4,1 1.4,5.2 0.4,6 3.8,6|0.4,3 2.8,3";
        case '<': return "4,0.6 0,3 4,5.4";
        case '>': return "0,0.6 4,3 0,5.4";
        case '(': return "3,-0.4 1.8,0.8 1.8,5.2 3,6.4";
        case ')': return "1,-0.4 2.2,0.8 2.2,5.2 1,6.4";
        case '\\': return "0,0 4,6";
        case '/': return "4,0 0,6";
        case '$': return "4,1.4 3,0.6 1,0.6 0,1.6 0,2.4 1,3 3,3 4,3.6 4,4.4 3,5.4 1,5.4 0,4.6|2,-0.4 2,6.4";
        case '\'': return "2,0 2,2";
        case '~': return "0,3.4 1,2.4 3,3.6 4,2.6";
        case '%': return "4,0 0,6|0.4,0.4 1.6,0.4 1.6,1.6 0.4,1.6 0.4,0.4|2.4,4.4 3.6,4.4 3.6,5.6 2.4,5.6 2.4,4.4";
        case '+': return "2,1 2,5|0,3 4,3";
        case '*': return "2,0.8 2,5.2|0.2,1.9 3.8,4.1|0.2,4.1 3.8,1.9";
        case '=': return "0,2 4,2|0,4 4,4";
        case '@': return "3,4.2 3,2 1.6,2 1,2.6 1,3.6 1.6,4.2 4,4.2 4,1 3,0 1,0 0,1 0,5 1,6 3.6,6";
        case '_': return "0,6.4 4,6.4";
        case '-': return "0.6,3.2 3.4,3.2";
        case ';': return "2,2 2,2.2|2.2,4.8 1.4,6.8";
        case ',': return "2.2,5 1.4,7";
        case ':': return "2,2 2,2.2|2,5.6 2,5.8";
        case '.': return "2,5.6 2,5.8";
        // The CLIE NX73V and NX80V's symbols, in Latin-1, with the euro at 0x80.
        case '\x80': return "3.8,0.4 2.4,0 1.4,0.6 0.9,2 0.9,4 1.4,5.4 2.4,6 3.8,5.6|0,2.3 3,2.3|0,3.7 3,3.7";
        case '\xb0': return "1.4,0 2.6,0 3,0.4 3,1.6 2.6,2 1.4,2 1,1.6 1,0.4 1.4,0";
        case '\xdf': return "0.4,6.8 0.4,1 1.4,0 2.6,0 3.4,0.8 3.4,1.8 2.4,2.6 3.6,3.6 3.6,5.2 2.8,6 1.6,6";
        case '\xe0': return "0.4,2 3,2 3.6,2.6 3.6,6 1,6 0.4,5.4 0.4,4.6 1,4 3.6,4|1.2,-0.4 2.4,0.7";
        case '\xe2': return "0.4,2 3,2 3.6,2.6 3.6,6 1,6 0.4,5.4 0.4,4.6 1,4 3.6,4|0.8,0.7 2,-0.5 3.2,0.7";
        case '\xe4': return "0.4,2 3,2 3.6,2.6 3.6,6 1,6 0.4,5.4 0.4,4.6 1,4 3.6,4|1,0 1,0.2|3,0 3,0.2";
        case '\xe7': return "3.6,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6|2.2,6 2.2,7.6 1.2,7.6";
        case '\xe8': return "0.4,4 3.6,4 3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6|1.2,-0.4 2.4,0.7";
        case '\xe9': return "0.4,4 3.6,4 3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6|2.8,-0.4 1.6,0.7";
        case '\xea': return "0.4,4 3.6,4 3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6|0.8,0.7 2,-0.5 3.2,0.7";
        case '\xeb': return "0.4,4 3.6,4 3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6|1,0 1,0.2|3,0 3,0.2";
        case '\xec': return "2,2 2,6|1.2,-0.4 2.4,0.7";
        case '\xee': return "2,2 2,6|0.8,0.7 2,-0.5 3.2,0.7";
        case '\xef': return "2,2 2,6|1,0 1,0.2|3,0 3,0.2";
        case '\xf1': return "0.4,6 0.4,2 3,2 3.6,2.6 3.6,6|0.6,0.6 1.4,-0.1 2.6,0.5 3.4,-0.2";
        case '\xf2': return "1,2 3,2 3.6,2.6 3.6,5.4 3,6 1,6 0.4,5.4 0.4,2.6 1,2|1.2,-0.4 2.4,0.7";
        case '\xf4': return "1,2 3,2 3.6,2.6 3.6,5.4 3,6 1,6 0.4,5.4 0.4,2.6 1,2|0.8,0.7 2,-0.5 3.2,0.7";
        case '\xf6': return "1,2 3,2 3.6,2.6 3.6,5.4 3,6 1,6 0.4,5.4 0.4,2.6 1,2|1,0 1,0.2|3,0 3,0.2";
        case '\xf9': return "0.4,2 0.4,5.4 1,6 3.6,6 3.6,2|1.2,-0.4 2.4,0.7";
        case '\xfb': return "0.4,2 0.4,5.4 1,6 3.6,6 3.6,2|0.8,0.7 2,-0.5 3.2,0.7";
        case '\xfc': return "0.4,2 0.4,5.4 1,6 3.6,6 3.6,2|1,0 1,0.2|3,0 3,0.2";
        // The CLIE NZ90's.
        case '\xc4': return "0,6 0,2 1,1 3,1 4,2 4,6|0,3.9 4,3.9|1,-0.7 1,-0.5|3,-0.7 3,-0.5";
        case '\xc7': return "4,0 1,0 0,1 0,5 1,6 4,6|2.2,6 2.2,7.6 1.2,7.6";
        case '\xd6': return "1,1 3,1 4,2 4,5 3,6 1,6 0,5 0,2 1,1|1,-0.7 1,-0.5|3,-0.7 3,-0.5";
        case '\xdc': return "0,1 0,5 1,6 3,6 4,5 4,1|1,-0.7 1,-0.5|3,-0.7 3,-0.5";
        // Used by the Dana legends.
        case 'd': return "3.6,0 3.6,6 1,6 0.4,5.4 0.4,2.6 1,2 3.6,2";
        case 'j': return "2.6,2 2.6,7.4 2,8 0.6,8|2.6,0.4 2.6,0.6";
        case 'm': return "0,6 0,2 1.6,2 2,2.4 2,6|2,2.4 2.4,2 3.6,2 4,2.4 4,6";
        case 'q': return "3.6,8 3.6,2 1,2 0.4,2.6 0.4,5.4 1,6 3.6,6";
        case 'u': return "0.4,2 0.4,5.4 1,6 3.6,6 3.6,2";
        case 'v': return "0.4,2 2,6 3.6,2";
        case 'w': return "0,2 1,6 2,3.4 3,6 4,2";
        case 'x': return "0.4,2 3.6,6|3.6,2 0.4,6";
        case 'y': return "0.4,2 0.4,5.4 1,6 3.6,6|3.6,2 3.6,7.4 3,8 0.6,8";
        case 'z': return "0.4,2 3.6,2 0.4,6 3.6,6";
        case '`': return "1.4,0 2.4,1.4";
        case '!': return "2,0 2,4|2,5.6 2,5.8";
        case '^': return "0.6,2 2,0 3.4,2";
        case '&': return "4,6 1,2 1,0.8 1.8,0 2.6,0 3.2,0.8 3.2,1.6 0,4 0,5.2 0.8,6 2.4,6 4,3.6";
        case '{': return "3,-0.4 2.2,0 2,0.6 2,2.4 1.2,3 2,3.6 2,5.4 2.2,6 3,6.4";
        case '}': return "1,-0.4 1.8,0 2,0.6 2,2.4 2.8,3 2,3.6 2,5.4 1.8,6 1,6.4";
        case '[': return "3,-0.4 1.8,-0.4 1.8,6.4 3,6.4";
        case ']': return "1,-0.4 2.2,-0.4 2.2,6.4 1,6.4";
        case '|': return "2,-0.4 2,6.4";
        case '"': return "1.4,0 1.4,2|2.6,0 2.6,2";
        case '?': return "0,1 1,0 3,0 4,1 4,2 2,3.4 2,4.2|2,5.6 2,5.8";
        default: return nullptr;
    }
}

struct Tg50Glyph {
    std::vector<std::array<float,4>> segments;
    float left, advance;
};
const Tg50Glyph& tg50Glyph(char c) {
    // Parsed once; C++ makes the static's set-up thread-safe.
    static const auto glyphs=[] {
        std::array<Tg50Glyph,256> g{};
        for(int i=0;i<256;++i) {
            g[i].left=0;g[i].advance=3;
            const char* p=tg50GlyphStrokes(char(i));
            if(!p)continue;
            float minX=1e9f,maxX=-1e9f,px=0,py=0;bool first=true;
            while(*p) {
                char* end;
                const float x=std::strtof(p,&end);p=end+1;
                const float y=std::strtof(p,&end);p=end;
                if(!first)g[i].segments.push_back({px,py,x,y});
                minX=std::min(minX,x);maxX=std::max(maxX,x);
                px=x;py=y;first=false;
                if(*p=='|')first=true;
                if(*p)++p;
            }
            g[i].left=minX;g[i].advance=maxX-minX+1.8f;
        }
        return g;
    }();
    return glyphs[static_cast<unsigned char>(c)];
}
// Distance from (x,y) to a line of text, both in cells of the font scaled by size, centred
// across x with the cap height from y 0 to 6.
float tg50TextDistance(const char* text, float x, float y, float size) {
    float total=0;
    for(const char* c=text;*c;++c)total+=tg50Glyph(*c).advance;
    float pen=-(total-1.8f)*0.5f*size,d=1e9f;
    for(const char* c=text;*c;++c) {
        const auto& g=tg50Glyph(*c);
        const float gx=(x-pen)/size+g.left;
        for(const auto& s:g.segments)d=std::min(d,segment(gx,y/size,s[0],s[1],s[2],s[3]));
        pen+=g.advance*size;
    }
    return d*size;
}
float tg50TextWidth(const char* text, float size) {
    float total=0;
    for(const char* c=text;*c;++c)total+=tg50Glyph(*c).advance;
    return (total-1.8f)*size;
}

// Pilot silkscreen, 2 units per LCD pixel: pale speckled grey-green print with dark discs and
// light glyphs, each disc's name arcing over it, one Graffiti box split by triangles and small
// slanted abc and 123 labels with dots in its lower corners.
void paintPilotSilkscreen(Canvas& canvas, const DeviceSilkscreen& silk) {
    const float W=silk.width,H=silk.height;
    const bool early=silk.style==SilkscreenStyle::pilotEarly;
    const Rgb panelTop=early ? Rgb{202,208,202} : Rgb{176,186,166};
    const Rgb panelBottom=early ? Rgb{185,192,187} : Rgb{164,174,154};
    const Rgb ink=early ? Rgb{70,74,70} : Rgb{40,44,40};
    const Rgb discTop=early ? Rgb{92,97,94} : Rgb{62,66,64};
    const Rgb discBottom=early ? Rgb{66,71,68} : Rgb{34,37,36};
    const Rgb glyph=early ? Rgb{220,225,217} : Rgb{190,198,180};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return (mix(panelTop,panelBottom,y/H)+Rgb{10,10,10}*speckle(x,y))*(1-0.07f*t*t);
    });
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{60,64,58};});
    const float bx0=silk.letters.x+7,bx1=silk.numbers.x+silk.numbers.w-7,by0=3,by1=H-3;
    const SDL_Rect frame{int(bx0),int(by0),int(bx1-bx0),int(by1-by0)};
    const float split=silk.numbers.x;
    const std::array<std::array<float,2>,3> top{{{split-4.5f,by0},{split+4.5f,by0},{split,by0+6}}};
    const std::array<std::array<float,2>,3> bottom{{{split-4.5f,by1},{split+4.5f,by1},{split,by1-6}}};
    canvas.paint(0,0,W,H,[&](float x,float y) {
        return canvas.edge(std::min({std::fabs(deviceRoundedDistance(frame,6,x,y))-0.8f,polygon(x,y,top),polygon(x,y,bottom)}));
    },[&](float,float,Rgb) {return ink;});
    for(size_t i=0;i<silk.count;++i) {
        const auto& button=silk.buttons[i];
        const SDL_Rect& r=button.bounds;
        const float cx=r.x+r.w*0.5f;
        if(button.icon==SilkscreenIcon::letters || button.icon==SilkscreenIcon::numbers) {
            const bool letters=button.icon==SilkscreenIcon::letters;
            const float k=0.85f,tx=letters ? bx0+15 : bx1-15,base=by1-7;
            const float slant=degrees(letters ? 24 : -24),cs=std::cos(slant),sn=std::sin(slant);
            canvas.paint(tx-14*k,base-12*k,tx+14*k,base+6*k,[&](float x,float y) {
                const float u=(x-tx)*cs+(y-base)*sn,v=-(x-tx)*sn+(y-base)*cs;
                return canvas.edge(textDistance(letters ? "abc" : "123",u/k,v/k)*k-0.75f*k);
            },[&](float,float,Rgb) {return ink;});
            const float dx=letters ? bx0+7 : bx1-7,dy=by1-4.5f;
            canvas.paint(dx-3,dy-3,dx+3,dy+3,[&](float x,float y) {return canvas.edge(std::hypot(x-dx,y-dy)-1.8f);},
                         [&](float,float,Rgb) {return ink;});
            continue;
        }
        // A dark disc low in its rectangle with a light glyph, and its name arcing over it.
        const float cy=r.y+r.h*0.5f+3,R=16;
        canvas.paint(cx-R-1,cy-R-1,cx+R+1,cy+R+1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-R);},
                     [&](float x,float y,Rgb) {return mix(discTop,discBottom,clamp01((y-cy+R)/(2*R)))*(1-0.05f*clamp01((x-cx)/R));});
        canvas.paint(cx-R,cy-R,cx+R,cy+R,[&](float x,float y) {
            const float u=(x-cx)*19/R,v=(y-cy)*19/R;
            float d;
            if(button.icon==SilkscreenIcon::pilotApplications) {
                // A swoosh curving up to the right into an arrowhead.
                const float a1=degrees(318),c=std::cos(a1),s=std::sin(a1);
                const std::array<std::array<float,2>,3> head{{{2+11*c-6*s,5+11*s+6*c},{2+17*c,5+17*s},{2+5*c,5+5*s}}};
                d=std::min(arc(u,v,2,5,11,degrees(150),a1)-2.4f,polygon(u,v,head));
            } else {
                d=silkscreenDiscGlyph(button.icon,u,v);
            }
            return canvas.edge(d*R/19);
        },[&](float,float,Rgb) {return glyph;});
        // Upper-case label, each letter turned to sit on a circle round the disc, as big as the
        // cell allows with tight spacing. Strokes stay at least about 0.7 px wide so the words
        // still read at small scales.
        const char* label=button.label;
        const float size=0.85f,base=R+2,track=1.f;
        float total=0;
        for(const char* c=label;*c;++c)total+=(tg50Glyph(*c).advance-track)*size;
        const float reach=base+6*size+1,weight=std::max(0.5f,0.36f/canvas.s);
        canvas.paint(cx-reach,cy-reach,cx+reach,cy,[&](float x,float y) {
            float d=1e9f,pen=-total*0.5f;
            for(const char* c=label;*c;++c) {
                const float adv=(tg50Glyph(*c).advance-track)*size,a=degrees(-90)+(pen+adv*0.5f)/base;
                pen+=adv;
                const float nx=std::cos(a),ny=std::sin(a),qx=x-cx,qy=y-cy;
                const char one[2]={char(std::toupper(*c)),0};
                d=std::min(d,tg50TextDistance(one,-qx*ny+qy*nx,6*size-(qx*nx+qy*ny-base),size));
            }
            return canvas.edge(d-weight);
        },[&](float,float,Rgb) {return ink;});
    }
}

// Visor silkscreen, 2 units per LCD pixel: dark grey print straight on the light panel. Full-height
// lines close the side columns, a short line splits each, a triangle at the top and bottom marks
// the Graffiti split, abc and 123 sit at a slant over a dot, and a small half-filled disc in the
// lower left is contrast.
void paintVisorSilkscreen(Canvas& canvas, const DeviceSilkscreen& silk) {
    const float W=silk.width,H=silk.height;
    // The Prism's glass: a cooler panel under bluer, fainter print.
    const bool prism=silk.style==SilkscreenStyle::visorPrism;
    const Rgb ink=prism ? Rgb{92,100,122} : Rgb{54,58,60};
    const Rgb panelTop=prism ? Rgb{196,203,210} : Rgb{198,203,194},panelFoot=prism ? Rgb{184,191,198} : Rgb{186,191,182};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return (mix(panelTop,panelFoot,y/H)+Rgb{4,4,4}*speckle(x,y))*(1-0.06f*t*t);
    });
    const float left=silk.letters.x,right=silk.numbers.x+silk.numbers.w,split=silk.numbers.x;
    float divide=H*0.5f;
    for(size_t i=0;i<silk.count;++i)if(silk.buttons[i].icon==SilkscreenIcon::menu)divide=silk.buttons[i].bounds.y;
    const std::array<std::array<float,2>,3> top{{{split-5,1.5f},{split+5,1.5f},{split,7.5f}}};
    const std::array<std::array<float,2>,3> bottom{{{split-5,H-1.5f},{split+5,H-1.5f},{split,H-7.5f}}};
    canvas.paint(0,0,W,H,[&](float x,float y) {
        float d=std::min(std::fabs(x-left),std::fabs(x-right))-0.85f;
        d=std::min(d,std::max(std::fabs(y-divide)-0.85f,std::min(x-left,right-x)));
        return canvas.edge(std::min({d,polygon(x,y,top),polygon(x,y,bottom)}));
    },[&](float,float,Rgb) {return ink;});
    for(size_t i=0;i<silk.count;++i) {
        const auto& button=silk.buttons[i];
        const SDL_Rect& r=button.bounds;
        if(button.icon==SilkscreenIcon::letters || button.icon==SilkscreenIcon::numbers) {
            const bool letters=button.icon==SilkscreenIcon::letters;
            const float k=0.85f,tx=letters ? left+14 : right-14,base=H-10;
            const float slant=degrees(letters ? 24 : -24),cs=std::cos(slant),sn=std::sin(slant);
            canvas.paint(tx-14*k,base-12*k,tx+14*k,base+6*k,[&](float x,float y) {
                const float u=(x-tx)*cs+(y-base)*sn,v=-(x-tx)*sn+(y-base)*cs;
                return canvas.edge(textDistance(letters ? "abc" : "123",u/k,v/k)*k-0.75f*k);
            },[&](float,float,Rgb) {return ink;});
            const float dx=letters ? left+6 : right-6,dy=H-5;
            canvas.paint(dx-3,dy-3,dx+3,dy+3,[&](float x,float y) {return canvas.edge(std::hypot(x-dx,y-dy)-1.7f);},
                         [&](float,float,Rgb) {return ink;});
            continue;
        }
        if(button.icon==SilkscreenIcon::contrast) {
            const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f;
            canvas.paint(cx-5,cy-5,cx+5,cy+5,[&](float x,float y) {
                const float disc=std::hypot(x-cx,y-cy);
                return canvas.edge(std::min(std::fabs(disc-3.6f)-0.6f,std::max(disc-3.6f,x-cx)));
            },[&](float,float,Rgb) {return ink;});
            continue;
        }
        // The glyph in the middle of its printed cell, which runs from the panel's edge to the split.
        const float cx=r.x+r.w*0.5f,cy=r.y<divide ? divide*0.5f : (divide+H)*0.5f;
        canvas.paint(cx-20,cy-20,cx+20,cy+20,[&](float x,float y) {
            const float u=x-cx,v=y-cy;
            float d=1e9f;
            switch(button.icon) {
                case SilkscreenIcon::home: d=silkscreenDiscGlyph(SilkscreenIcon::home,u/1.1f,v/1.1f)*1.1f;break;
                case SilkscreenIcon::find: {
                    // An open magnifier: ring and handle.
                    d=std::min(ring(u,v,2.5f,-3,8)-1.3f,segment(u,v,-3.4f,2.6f,-10,9.5f)-2.2f);
                    break;
                }
                case SilkscreenIcon::calc: {
                    // A calculator: outlined body and display, three rows of three keys.
                    d=std::fabs(deviceRoundedDistance(SDL_Rect{-9,-12,18,24},2.5f,u,v))-1.1f;
                    d=std::min(d,std::fabs(box(u,v,-5.5f,-8.5f,5.5f,-3.5f))-0.8f);
                    for(float kx:{-4.5f,0.f,4.5f})for(float ky:{0.5f,4.5f,8.5f})d=std::min(d,box(u,v,kx-1.4f,ky-1.3f,kx+1.4f,ky+1.3f)-0.3f);
                    break;
                }
                case SilkscreenIcon::menu: {
                    // A sheet with a dark title bar and a grid of entries, a small arrow by its top right.
                    d=std::fabs(box(u,v,-10,-7,6,11))-1;
                    d=std::min(d,box(u,v,-10,-7,6,-3.5f));
                    for(float kx:{-6.f,-2.f,2.f})for(float ky:{0.f,3.6f,7.2f})d=std::min(d,box(u,v,kx-1.2f,ky-1.1f,kx+1.2f,ky+1.1f));
                    const std::array<std::array<float,2>,3> head{{{7.5f,-1},{12.5f,-1},{10,2.5f}}};
                    d=std::min({d,arc(u,v,6,-1,4,degrees(-90),degrees(0))-0.9f,polygon(u,v,head)});
                    break;
                }
                default: break;
            }
            return canvas.edge(d);
        },[&](float,float,Rgb) {return ink;});
    }
}

// What's printed on and under each TG50 keyboard key, in tg50Key order (drive 2-7, column
// 0-6): the face, a second character at its lower right, the blue symbol under the key, a red
// one, and a drawn mark for keys without words.
enum class Tg50Mark { none, blueBar, redBar, up, down, left, right, enter };
struct Tg50Legend { const char* face; const char* second; const char* blue; const char* red; Tg50Mark mark; };
const Tg50Legend tg50Legends[42]={
    {"Caps","","","",Tg50Mark::none},{"Q","","1","",Tg50Mark::none},{"W","","2","",Tg50Mark::none},
    {"E","","3","",Tg50Mark::none},{"R","","4","",Tg50Mark::none},{"T","","5","",Tg50Mark::none},
    {"H","","\\","",Tg50Mark::none},
    {"Tab","","","",Tg50Mark::none},{"Y","","6","",Tg50Mark::none},{"U","","7","",Tg50Mark::none},
    {"I","","8","",Tg50Mark::none},{"O","","9","",Tg50Mark::none},{"P","","0","",Tg50Mark::none},
    {"J","","$","",Tg50Mark::none},
    {"Shift","","","",Tg50Mark::none},{"A","","#","",Tg50Mark::none},{"S","","<","",Tg50Mark::none},
    {"D","",">","",Tg50Mark::none},{"F","","(","",Tg50Mark::none},{"G","",")","",Tg50Mark::none},
    {"K","","'","",Tg50Mark::none},
    {"Ctrl","","","",Tg50Mark::none},{"Z","","","",Tg50Mark::none},{"X","","","",Tg50Mark::none},
    {"C","","%","",Tg50Mark::none},{"V","","+","",Tg50Mark::none},{"B","","/","",Tg50Mark::none},
    {"L","","~","",Tg50Mark::none},
    {"","","","",Tg50Mark::blueBar},{"N","","*","",Tg50Mark::none},{"M","","=","",Tg50Mark::none},
    {";",",","","",Tg50Mark::none},{":",".","","",Tg50Mark::none},{"","","","",Tg50Mark::up},
    {"","","","",Tg50Mark::down},
    {"","","","",Tg50Mark::redBar},{"Space","","","",Tg50Mark::none},{"@","_","-","",Tg50Mark::none},
    {"","","","",Tg50Mark::left},{"","","","",Tg50Mark::right},{"","","","",Tg50Mark::enter},
    {"BS","","","Del",Tg50Mark::none},
};
const Rgb tg50Blue{38,78,178},tg50Red{196,44,40};

// A CLIE keyboard key: a domed silver cap drawn inset in r with its legend (tg50Legends' layout),
// dark and amber while held, and the symbols printed under it. Digits under a key print dark when
// darkDigits, blue otherwise; page is the colour of the PgUp and PgDn words.
void paintClieKeyCap(Canvas& canvas, const SDL_Rect& r, float corner, bool held, const Tg50Legend& legend,
                     const SilverKeyLook& caps, float capInset, bool darkDigits, Rgb page) {
    const Rgb ink{62,62,68},glow{226,146,44};
    paintSilverKey(canvas,r,corner,held,DeviceControlIcon::legend,1,caps,false,capInset);
    const float sink=held ? 0.7f : 0,cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f+sink;
    const Rgb face=held ? glow : ink;
    auto text=[&](const char* t,float tx,float ty,float size,float weight,Rgb colour) {
        const float hw=tg50TextWidth(t,size)*0.5f+2,top=ty-2*size,bottom=ty+8*size+1;
        canvas.paint(tx-hw,top,tx+hw,bottom,[&](float x,float y) {
            return canvas.edge(tg50TextDistance(t,x-tx,y-ty,size)-weight);
        },[&](float,float,Rgb) {return colour;});
    };
    if(*legend.second) {
        // Two symbols: one at the upper left, the other at the lower right.
        text(legend.face,r.x+8,r.y+3.5f+sink,1.1f,0.65f,face);
        text(legend.second,r.x+r.w-8,r.y+r.h-11.5f+sink,1.1f,0.65f,face);
    } else if(*legend.face) {
        const bool word=std::strlen(legend.face)>1;
        const float size=word ? 1.05f : 1.45f;
        text(legend.face,cx,cy-3*size,size,word ? 0.6f : 0.75f,face);
    }
    // Shapes for the keys without words: the shift bars, arrows and Enter.
    auto shape=[&](auto distance,Rgb colour) {
        canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h+1,[&](float x,float y) {return canvas.edge(distance(x-cx,y-cy));},
                     [&](float,float,Rgb) {return colour;});
    };
    auto triangle=[&](float dx,float dy,float s) {
        // Points along (dx,dy), centred on the key, s across.
        return [=](float x,float y) {
            const std::array<std::array<float,2>,3> t{{{dx*s*0.6f,dy*s*0.6f},
                {-dx*s*0.4f-dy*s*0.6f,-dy*s*0.4f+dx*s*0.6f},{-dx*s*0.4f+dy*s*0.6f,-dy*s*0.4f-dx*s*0.6f}}};
            return polygon(x,y,t);
        };
    };
    switch(legend.mark) {
        case Tg50Mark::blueBar: case Tg50Mark::redBar: {
            const Rgb c=legend.mark==Tg50Mark::blueBar ? tg50Blue : tg50Red;
            shape([&](float x,float y) {return segment(x,y,-r.w*0.3f,0,r.w*0.3f,0)-1.3f;},held ? c*0.8f : c);
            break;
        }
        case Tg50Mark::up: case Tg50Mark::down: {
            // The arrows page up and down on the red layer.
            const float dir=legend.mark==Tg50Mark::up ? -1 : 1;
            shape([&](float x,float y) {return triangle(0,dir,6)(x,y+3.6f);},face);
            text(dir<0 ? "PgUp" : "PgDn",cx,cy+1.6f,0.62f,0.42f,held ? glow : page);
            break;
        }
        case Tg50Mark::left: case Tg50Mark::right:
            shape(triangle(legend.mark==Tg50Mark::left ? -1 : 1,0,6.4f),face);
            break;
        case Tg50Mark::enter:
            // Return arrow: down from the right, then left to a head.
            shape([&](float x,float y) {
                float d=std::min(segment(x,y,7,-4,7,1.6f),segment(x,y,7,1.6f,-6,1.6f))-0.75f;
                return std::min(d,std::min(segment(x,y,-7.4f,1.6f,-3.8f,-1.6f),segment(x,y,-7.4f,1.6f,-3.8f,4.8f))-0.75f);
            },face);
            break;
        case Tg50Mark::none: break;
    }
    // Printed under the key, towards its right.
    if(*legend.blue)text(legend.blue,r.x+r.w-7,r.y+r.h+3.2f,0.72f,0.5f,
                         darkDigits && std::isdigit(static_cast<unsigned char>(*legend.blue)) ? ink : tg50Blue);
    if(*legend.red)text(legend.red,r.x+r.w-9,r.y+r.h+3.2f,0.72f,0.5f,tg50Red);
}

// The body's lower corners rounded off into the window background: radius r at x0 (left) and x1
// (right), the body ending at bottom.
void paintRoundFoot(Canvas& canvas, float x0, float x1, float bottom, float r, Rgb background, bool left, bool right) {
    for(int side=0;side<2;++side) {
        if(!(side ? right : left))continue;
        const float cx=side ? x1-r : x0+r,cy=bottom-r;
        canvas.paint(side ? cx : x0,cy,side ? x1 : cx,bottom,[&](float x,float y) {
            return canvas.edge(r-std::hypot(x-cx,y-cy));
        },[&](float,float,Rgb) {return background;});
    }
}

// Colours of a Jog Dial wheel: dark at its sides, light across its crown, and its outline.
struct JogWheelLook { Rgb side, crown, edge; };

// The CLIÉ Jog Dial and Back on the side tab (clieJogKey), in strip units with ox to the left and
// clipped to the tab: silver up and down keys with chevrons either side of a ridged wheel that
// presses in, then a silver Back key. Every CLIÉ draws it with this look.
const SilverKeyLook clieJogLook{Rgb{92,90,88},Rgb{240,239,236},Rgb{196,194,190},Rgb{14,14,14},Rgb{226,223,216},
                                Rgb{60,60,66},Rgb{50,50,56},1.1f,0.74f};
void paintCompactKeySymbol(Canvas& canvas, const SDL_Rect& rect, DeviceControlIcon icon, Rgb ink) {
    const float cx = rect.x + rect.w * 0.5f;
    const float cy = rect.y + rect.h * 0.5f;
    canvas.paint(cx-7,cy-7,cx+7,cy+7,[&](float x,float y) {
        x -= cx;
        y -= cy;
        if (icon == DeviceControlIcon::power) {
            const float rim = arc(x,y,0,0.5f,4.5f,degrees(-51),degrees(231));
            return canvas.edge(std::min(rim,segment(x,y,0,-5,0,0))-0.75f);
        }
        const float sign = icon == DeviceControlIcon::up ? -1.f : 1.f;
        return canvas.edge(std::min(segment(x,y,-4,-2*sign,0,2*sign),
                                    segment(x,y,0,2*sign,4,-2*sign))-0.75f);
    },[&](float,float,Rgb) {return ink;});
}

void paintClieJog(Canvas& canvas, const DeviceControlProfile& profile, int ox, DeviceKeyMask pressed) {
    const SilverKeyLook& keys=clieJogLook;
    const Rgb ink{62,62,68},glow{226,146,44};
    const JogWheelLook look{Rgb{54,62,52},Rgb{170,179,159},Rgb{55,59,51}};
    canvas.clipLeft=profile.sideTab.x;
    canvas.clipRight=profile.sideTab.x+profile.sideTab.w;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const DeviceButton* jog[3]={nullptr,nullptr,nullptr};const DeviceButton* back=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key==keyIdJogUp)jog[0]=&b;
        if(b.key==keyIdJogPress)jog[1]=&b;
        if(b.key==keyIdJogDown)jog[2]=&b;
        if(b.key==keyIdBack)back=&b;
    }
    if(jog[0] && jog[1] && jog[2]) {
        for(int part : {0,2}) {
            const auto& button=*jog[part];
            const SDL_Rect r=shifted(button.bounds);
            paintSilverKey(canvas,r,6,down(button.key),button.icon,0.62f,keys,false);
            const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f,dir=part ? 1.f : -1.f;
            canvas.paint(cx-6,cy-4,cx+6,cy+4,[&](float x,float y) {
                return canvas.edge(std::min(segment(x,y,cx-4,cy-dir*2,cx,cy+dir*2),
                                            segment(x,y,cx+4,cy-dir*2,cx,cy+dir*2))-0.7f);
            },[&](float,float,Rgb) {return down(button.key) ? glow : ink;});
        }
        const SDL_Rect wheel=shifted(jog[1]->bounds);
        const bool held=down(keyIdJogPress);
        auto d=[&](float x,float y) {return deviceRoundedDistance(wheel,deviceButtonCorner(profile,*jog[1]),x,y);};
        canvas.paint(wheel.x,wheel.y,wheel.x+wheel.w,wheel.y+wheel.h,
            [&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
                const float across=clamp01((x-wheel.x)/wheel.w);
                const float end=clamp01(std::min(y-wheel.y,wheel.y+wheel.h-y)/9);
                const float ridge=0.82f+0.18f*std::cos(y*2.4f);
                Rgb col=mix(look.side,look.crown,std::sin(across*3.14159265f));
                return col*(ridge*(0.65f+0.35f*end)*(held ? 0.62f : 1.f));
            });
        canvas.paint(wheel.x,wheel.y,wheel.x+wheel.w,wheel.y+wheel.h,
            [&](float x,float y) {return canvas.edge(std::fabs(d(x,y)+0.8f)-0.4f)*0.65f;},
            [&](float,float,Rgb) {return look.edge;});
    }
    if(back) {
        const SDL_Rect r=shifted(back->bounds);
        paintSilverKey(canvas,r,deviceButtonCorner(profile,*back),down(keyIdBack),back->icon,0.62f,keys);
    }
}

// Sony PEGA-GC10 game controller: a light silver-grey moulded body with a darker side wall under
// its face, two pale dishes (four round arrow keys with olive rings on the left, A with a red ring
// and B with a blue one on the right), dark grey Home, Menu, X and Y in white collars, the printed
// name and a Hold slide. Strip units.
struct GcLook {
    Rgb faceTop{214,220,230}, faceBottom{170,178,192}, side{124,130,142}, outline{96,100,108};
    Rgb dishTop{164,170,182}, dishBottom{232,236,242};
    Rgb ink{112,116,124}, glow{226,146,44};
    Rgb olive{146,154,58}, red{198,90,56}, blue{54,76,178};
};
const GcLook gcLook{};
float gcSmoothMin(float a, float b, float k) {return 0.5f*(a+b-std::sqrt((a-b)*(a-b)+k*k));}

// A moulded part of the body: d is its outline; the face is the same outline raised by lift, so
// the side wall shows below it.
template <class D>
void paintGcBody(Canvas& canvas, D d, float x0, float y0, float x1, float y1, float lift) {
    const GcLook& look=gcLook;
    canvas.paint(x0-6,y0-lift-4,x1+6,y1+8,[&](float x,float y) {return clamp01((4-d(x,y-3))/8)*0.5f;},
                 [](float,float,Rgb) {return Rgb{34,32,30};});
    canvas.paint(x0-1,y0-1,x1+1,y1+1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
        return look.side*(0.9f+0.12f*clamp01((y1-y)/lift))+Rgb{3,3,3}*speckle(x*0.4f,y*0.4f);
    });
    canvas.paint(x0-1,y0-1,x1+1,y1+1,[&](float x,float y) {return canvas.edge(std::fabs(d(x,y))-0.4f)*0.8f;},
                 [&](float,float,Rgb) {return look.outline*0.8f;});
    // The face sits lift above the outline's top; t runs 0 to 1 down it.
    auto face=[&](float x,float y) {return d(x,y+lift);};
    const float top=y0-lift,bottom=y1-lift;
    canvas.paint(x0-1,top-1,x1+1,y1+1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-top)/(bottom-top));
        Rgb c=mix(look.faceTop,look.faceBottom,std::pow(t,1.3f));
        // Rounded over at the rim: brighter towards the top edge, darker towards the bottom.
        const float rim=clamp01(1+face(x,y)/3.5f);
        c=c*(1+0.1f*rim*(1-2*t));
        return c+Rgb{4,4,4}*speckle(x*0.6f,y*0.6f);
    });
    canvas.paint(x0-1,top-1,x1+1,y1+1,[&](float x,float y) {
        return canvas.edge(std::fabs(face(x,y)+1.1f)-0.4f)*0.7f*clamp01((top+18-y)/18);
    },[](float,float,Rgb) {return Rgb{252,253,255};});
    canvas.paint(x0-1,top-1,x1+1,y1+1,[&](float x,float y) {return canvas.edge(std::fabs(face(x,y))-0.35f)*0.45f;},
                 [&](float,float,Rgb) {return look.outline;});
}

// A shallow round dish in the face: shaded under its upper rim, lit towards the bottom.
void paintGcDish(Canvas& canvas, float cx, float cy, float r) {
    const GcLook& look=gcLook;
    auto d=[&](float x,float y) {return std::hypot(x-cx,y-cy)-r;};
    canvas.paint(cx-r-2,cy-r-2,cx+r+2,cy+r+2,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
        // Shaded more towards the upper rim, where the face falls away into the dish.
        const float t=clamp01(0.5f+0.5f*(y-cy)/r),rim=clamp01(1+d(x,y)/(r*0.4f));
        const Rgb c=mix(look.dishTop,look.dishBottom,std::pow(t,0.8f));
        return c*(1-0.1f*rim*clamp01(1-2*t));
    });
    // A dark crease round the upper rim and a light one round the lower.
    canvas.paint(cx-r-2,cy-r-2,cx+r+2,cy+r+2,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)+0.4f)-0.45f)*clamp01(0.2f+(cy-y)/r);
    },[&](float,float,Rgb) {return look.outline;});
    canvas.paint(cx-r-2,cy-r-2,cx+r+2,cy+r+2,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)-0.6f)-0.5f)*clamp01((y-cy)/r)*0.9f;
    },[](float,float,Rgb) {return Rgb{250,251,253};});
}

// A round key in its hit circle: a dark groove, a coloured ring (or a white collar for the dark
// keys), then a domed cap that sinks and darkens while held, with its glyph.
template <class Glyph>
void paintGcKey(Canvas& canvas, const SDL_Rect& r, bool dark, Rgb ring, bool held, Glyph glyph) {
    const GcLook& look=gcLook;
    const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f,R=r.w*0.5f,sink=held ? 0.7f : 0;
    auto d=[&](float x,float y) {return std::hypot(x-cx,y-cy);};
    const float x0=cx-R-3,y0=cy-R-3,x1=cx+R+3,y1=cy+R+4;
    // Lip of the hole, lit underneath, then the groove.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(d(x,y)-R-0.5f)-0.6f)*clamp01((y-cy)/R+0.2f);},
                 [](float,float,Rgb) {return Rgb{250,251,253};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)-R);},[](float,float,Rgb) {return Rgb{78,80,86};});
    const float ringOuter=R-0.9f,ringInner=dark ? R-4.2f : R-2.6f;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)-ringOuter);},[&](float,float y,Rgb) {
        const float t=clamp01((y-cy+R)/(2*R));
        return dark ? mix(Rgb{250,250,250},Rgb{196,198,204},t) : mix(ring*1.15f,ring*0.78f,t);
    });
    // The cap, domed and lit from above left.
    const float rc=ringInner-0.4f;
    auto cap=[&](float x,float y) {return std::hypot(x-cx,y-cy-sink)-rc;};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(cap(x,y));},[&](float x,float y,Rgb) {
        const float ux=(x-cx)/rc,uy=(y-cy-sink)/rc;
        const float light=clamp01(1-((ux+0.3f)*(ux+0.3f)+(uy+0.4f)*(uy+0.4f))*0.55f);
        Rgb c=dark ? mix(Rgb{62,64,70},Rgb{132,135,142},light) : mix(Rgb{196,198,200},Rgb{252,252,250},light);
        c=mix(c*0.82f,c,clamp01(-cap(x,y)/1.6f));
        return held ? c*0.76f : c;
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(cap(x,y)+0.9f)-0.35f)*(held ? 0.15f : 0.55f)*clamp01((cy-y)/rc);
    },[](float,float,Rgb) {return Rgb{255,255,255};});
    const Rgb ink=held ? look.glow : dark ? Rgb{164,168,176} : Rgb{168,170,174};
    canvas.paint(cx-rc,cy-rc+sink,cx+rc,cy+rc+sink,[&](float x,float y) {return canvas.edge(glyph(x-cx,y-cy-sink));},
                 [&](float,float,Rgb) {return ink;});
}

// Text in the TG50 stroke font scaled sx across and sy down, centred on cx with its cap top at y.
float gcText(const char* text, float x, float y, float cx, float top, float sx, float sy, float weight) {
    return tg50TextDistance(text,(x-cx)/sx,(y-top)/sy,1)*std::min(sx,sy)-weight;
}

// Everything on the pad for one arrangement: the keys of section, and the body, dishes and labels
// placed round them. Below draws the whole pad; around draws the grip holding keys between
// x0 and x1.
void paintClieGamepad(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                      DeviceControlSection section, float x0, float x1) {
    const GcLook& look=gcLook;
    auto key=[&](KeyId id) -> const DeviceButton* {
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            if(b.key==id && b.section==section && b.bounds.x>=x0 && b.bounds.x<x1)return &b;
        }
        return nullptr;
    };
    auto centre=[](const DeviceButton* b) {return std::pair<float,float>{b->bounds.x+b->bounds.w*0.5f,b->bounds.y+b->bounds.h*0.5f};};
    const bool below=section==DeviceControlSection::below;
    const auto* up=key(keyIdPadUp);const auto* b=key(keyIdPadB);
    // Body: below, the wide body with a lobe under X and Y for the Hold slide; around, one grip.
    if(below) {
        const SDL_Rect main{4,62,312,126},lobe{92,150,136,58};
        paintGcBody(canvas,[&](float x,float y) {
            return gcSmoothMin(deviceRoundedDistance(main,22,x,y),deviceRoundedDistance(lobe,20,x,y),12);
        },4,62,316,208,5);
    } else {
        const SDL_Rect grip{int(x0)+8,62,136,198};
        paintGcBody(canvas,[&](float x,float y) {return deviceRoundedDistance(grip,30,x,y);},x0+8,62,x0+144,260,5);
    }
    // Dishes round the arrows and round A and B.
    if(up) {
        const auto* down=key(keyIdPadDown);
        const auto [ux,uy]=centre(up);const auto [dx,dy]=centre(down);
        paintGcDish(canvas,ux,(uy+dy)*0.5f,(dy-uy)*0.5f+21);
    }
    if(b) {
        const auto* a=key(keyIdPadA);
        const auto [bx,by]=centre(b);const auto [ax,ay]=centre(a);
        paintGcDish(canvas,(ax+bx)*0.5f,(ay+by)*0.5f,std::hypot(bx-ax,by-ay)*0.5f+23);
    }
    auto held=[&](KeyId id) {return (pressed&deviceKeyBit(id))!=0;};
    // Arrow keys: faint moulded triangles pointing out.
    const std::pair<KeyId,std::pair<float,float>> arrows[]={{keyIdPadUp,{0,-1}},{keyIdPadDown,{0,1}},
                                                           {keyIdPadLeft,{-1,0}},{keyIdPadRight,{1,0}}};
    for(const auto& [id,dir]:arrows) {
        const auto* k=key(id);if(!k)continue;
        const float ux=dir.first,uy=dir.second,s=4.2f;
        paintGcKey(canvas,k->bounds,false,look.olive,held(id),[&](float x,float y) {
            const std::array<std::array<float,2>,3> t{{{ux*s,uy*s},{-ux*s*0.4f-uy*s*0.7f,-uy*s*0.4f+ux*s*0.7f},
                                                        {-ux*s*0.4f+uy*s*0.7f,-uy*s*0.4f-ux*s*0.7f}}};
            return polygon(x,y,t)+0.1f;
        });
    }
    // Lettered keys: A and B in their rings, X and Y dark.
    const struct {KeyId id; const char* text; bool dark; Rgb ring;} lettered[]={
        {keyIdPadA,"A",false,look.red},{keyIdPadB,"B",false,look.blue},{keyIdPadX,"X",true,{}},{keyIdPadY,"Y",true,{}},
        {keyIdPadHome,"",true,{}},{keyIdPadMenu,"",true,{}}};
    for(const auto& l:lettered) {
        const auto* k=key(l.id);if(!k)continue;
        const float size=l.dark ? 1.25f : 1.35f;
        paintGcKey(canvas,k->bounds,l.dark,l.ring,held(l.id),[&](float x,float y) {
            if(!*l.text)return 1e9f;
            return gcText(l.text,x,y,0,-3*size,size,size,0.55f);
        });
        // Home and Menu are named underneath.
        if(l.id==keyIdPadHome || l.id==keyIdPadMenu) {
            const auto [cx,cy]=centre(k);
            const char* name=l.id==keyIdPadHome ? "HOME" : "MENU";
            const float top=k->bounds.y+k->bounds.h+3.2f;
            canvas.paint(cx-12,top-1,cx+12,top+5,[&](float x,float y) {return canvas.edge(gcText(name,x,y,cx,top,0.62f,0.55f,0.32f));},
                         [&](float,float,Rgb) {return look.ink;});
        }
    }
    // Hold: a dark track with a silver knob that slides right to hold, showing an amber mark.
    if(const auto* hold=key(keyIdPadHold)) {
        const SDL_Rect t=hold->bounds;
        const bool on=held(keyIdPadHold);
        const float corner=t.h*0.5f;
        canvas.paint(t.x-2,t.y-2,t.x+t.w+2,t.y+t.h+3,[&](float x,float y) {return canvas.edge(std::fabs(deviceRoundedDistance(t,corner,x,y)-0.6f)-0.6f)*clamp01((y-t.y)/t.h);},
                     [](float,float,Rgb) {return Rgb{248,249,251};});
        canvas.paint(t.x-1,t.y-1,t.x+t.w+1,t.y+t.h+1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(t,corner,x,y));},
                     [&](float,float y,Rgb) {return mix(Rgb{40,42,46},Rgb{82,84,90},clamp01((y-t.y)/t.h));});
        const float mx=t.x+5.5f,my=t.y+t.h*0.5f;
        if(on)canvas.paint(mx-3,my-3,mx+3,my+3,[&](float x,float y) {return canvas.edge(std::hypot(x-mx,y-my)-2.0f);},
                           [&](float,float,Rgb) {return look.glow;});
        const SDL_Rect knob{on ? t.x+t.w-int(t.w*0.55f)-1 : t.x+1,t.y+1,int(t.w*0.55f),t.h-2};
        canvas.paint(knob.x-1,knob.y-1,knob.x+knob.w+1,knob.y+knob.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(knob,knob.h*0.5f,x,y));
        },[&](float x,float y,Rgb) {
            const Rgb c=mix(Rgb{236,238,242},Rgb{150,154,162},clamp01((y-knob.y)/knob.h));
            // Ridges to grip.
            const float rx=x-knob.x-knob.w*0.5f;
            return std::fabs(rx)<knob.w*0.3f ? c*(0.94f+0.06f*std::cos(rx*2.6f)) : c;
        });
        const float lx=t.x+t.w+12,ly=t.y+t.h*0.5f-1.7f;
        canvas.paint(lx-12,ly-1,lx+12,ly+5,[&](float x,float y) {return canvas.edge(gcText("HOLD",x,y,lx,ly,0.62f,0.55f,0.32f));},
                     [&](float,float,Rgb) {return look.ink;});
    }
}

// The TG50's gunmetal face, brushed and lit from above.
const Rgb tg50Body{150,148,144};

// One TG50 panel beside the screen in landscape, from x0 to x1 and y0 to y1: the TG50's brushed
// body with a grip of the game controller on it.
void paintClieGamepadPanel(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                           float x0, float x1, float y0, float y1) {
    const Rgb body=tg50Body;
    canvas.paint(x0,y0,x1,y1,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.05f,body*0.84f,std::pow(clamp01((y-y0)/(y1-y0)),1.2f));
        const float t=std::fabs(x-(x0+x1)*0.5f)/((x1-x0)*0.5f);
        c=c+Rgb{5,5,5}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*5.3f+std::sin(x*0.07f)*1.4f);
        return c*(1-0.08f*t*t);
    });
    paintClieGamepad(canvas,profile,pressed,DeviceControlSection::around,x0,x1);
}

// The jog tab in landscape with the game controller, on the TG50's brushed body: canvas in side
// tab units, upright or turned (Canvas::turned). Streaks run across the window either way; rows is
// the window's height in side tab units, for the light from above. Under or over the screen, a
// dark bezel edge where the bar meets the LCD.
void paintClieJogLandscape(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                           JogLandscape jog, float rows) {
    const Rgb body=tg50Body;
    // Window rows and columns, in side tab units, of a canvas point.
    auto window=[&](float x,float y) {
        return canvas.turned ? std::pair<float,float>{y+canvas.originY,-x-canvas.originX}
                             : std::pair<float,float>{x+canvas.originX,y+canvas.originY};
    };
    const float big=1e5f;
    canvas.paint(-big,-big,big,big,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const auto [wx,wy]=window(x,y);
        const float v=jog==JogLandscape::under ? wy+rows-canvas.h/canvas.s : wy;
        Rgb c=mix(body*1.05f,body*0.84f,std::pow(clamp01(v/rows),1.2f));
        return c+Rgb{5,5,5}*speckle(wx*0.05f,v*1.5f)+Rgb{2,2,2}*std::sin(v*5.3f+std::sin(wx*0.07f)*1.4f);
    });
    if(canvas.turned) {
        // The bezel's edge along the screen side of the bar: the canvas's top under the screen,
        // its bottom over it.
        const float edge=jog==JogLandscape::under ? 0.f : canvas.h/canvas.s;
        canvas.paint(-big,-big,big,big,[&](float x,float y) {
            const float d=std::fabs(window(x,y).second-edge);
            return canvas.edge(d-1.2f);
        },[](float,float,Rgb) {return Rgb{40,40,42};});
    }
    paintClieJog(canvas,profile,0,pressed);
    canvas.clipLeft=-1e9f;canvas.clipRight=1e9f;
}

// CLIE PEG-TG50: brushed champagne-silver body, an app row of round and slim silver keys, a
// silver QWERTY with printed legends and a left-side Jog Dial. The strip canvas is in strip
// units; the side tab canvas, beside the LCD or left of the keyboard, is in side tab units.
void paintTg50Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       const DeviceControlView& view, const DeviceControlTransform& transform, bool sidebar=false) {
    const int ox=(width-profile.width)/2;
    const float H=view.keyboard ? profile.height : profile.height-profile.keyboardHeight;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const Rgb background{26,26,28},body=tg50Body;
    // Window background round the body: beside the side tab, and below a hidden keyboard.
    canvas.paint(-canvas.originX,-canvas.originY,canvas.w/canvas.s-canvas.originX,canvas.h/canvas.s-canvas.originY,[](float,float) {return 1.f;},
                 [&](float,float,Rgb) {return background;});
    // Brushed metal: lit from above with fine horizontal streaks.
    auto brushed=[&](float x,float y,float top,float bottom,Rgb base) {
        Rgb c=mix(base*1.05f,base*0.84f,std::pow(clamp01((y-top)/(bottom-top)),1.2f));
        c=c+Rgb{5,5,5}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*5.3f+std::sin(x*0.07f)*1.4f);
        return c;
    };
    // Canvas units per strip unit, and where the strip's top edge sits on this canvas.
    const float k=sidebar ? transform.scale*profile.unit : 1.f;
    const float top=sidebar ? -transform.sidebarTop*profile.unit : 0.f;
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    // Texture coordinates in window pixels from the body's top left, shared by both canvases.
    canvas.paint(left,-canvas.originY,right,top+H*k,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float px=sidebar ? x/profile.unit+transform.sidebarLeft : transform.left+x*transform.scale;
        const float py=sidebar ? y/profile.unit+transform.sidebarTop : y*transform.scale;
        const float bodyWidth=transform.left+profile.width*transform.scale;
        const float t=std::fabs(px-bodyWidth*0.5f)/(bodyWidth*0.5f);
        return brushed(px,py,0,H*transform.scale,body)*(1-0.12f*t*t);
    });
    // The screen bezel's lower edge, then the body's foot.
    canvas.paint(left,top,right,top+3*k,[&](float,float y) {return canvas.edge(y-top-1.2f*k);},[](float,float,Rgb) {return Rgb{40,40,42};});
    canvas.paint(left,top,right,top+5*k,[&](float,float y) {return canvas.edge(std::fabs(y-top-2.2f*k)-0.6f*k)*0.8f;},
                 [](float,float,Rgb) {return Rgb{238,236,230};});
    canvas.paint(left,top+(H-3)*k,right,top+H*k,[&](float,float y) {return canvas.edge(std::fabs(y-top-(H-0.8f)*k)-0.8f*k)*0.6f;},
                 [](float,float,Rgb) {return Rgb{96,92,86};});
    // Rounded lower corners; the left one sits on the side tab's canvas when the tab is beside the
    // keyboard.
    {
        const bool tabBeside=view.sideTab && view.sideTabBesideKeyboard && view.keyboard;
        const float r=(view.keyboard ? 18.f : 10.f)*k;
        if(sidebar) {
            if(tabBeside)paintRoundFoot(canvas,left,right,top+H*k,r,background,true,false);
        } else {
            paintRoundFoot(canvas,left,right,top+H*k,r,background,!tabBeside,true);
        }
    }

    const SilverKeyLook keys{Rgb{92,90,88},Rgb{240,239,236},Rgb{196,194,190},Rgb{14,14,14},Rgb{226,223,216},
                             Rgb{60,60,66},Rgb{50,50,56},1.1f,0.74f};
    // Keyboard caps: slightly domed, drawn inside their hit areas so the rows show clear gaps.
    SilverKeyLook caps=keys;caps.dome=0.3f;
    const float capInset=1.3f;
    const Rgb ink{62,62,68};
    // The app row: main keys, or below ones with the game controller attached.
    auto appRow=[](const DeviceButton& b) {
        return b.section==DeviceControlSection::main || (b.section==DeviceControlSection::below && !clieGamepadKey(b.key));
    };
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdDown)dn=&profile.buttons[i];
    }
    // Icons printed above the app keys on a raised plate that holds the slim keys.
    const float iconY=17;
    auto printed=[&](DeviceControlIcon icon,float cx,float cy,float k) {
        canvas.paint(cx-10*k,cy-10*k,cx+10*k,cy+10*k,[&](float x,float y) {
            return canvas.edge(iconDistance(icon,(x-cx)/k,(y-cy)/k)*k-0.55f);
        },[&](float,float,Rgb) {return ink;});
    };
    // Menu and Find marks printed beside the round keys, in the gap between each key and the plate,
    // so they stay inside the strip with the keyboard hidden.
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key!=keyIdHome && b.key!=keyIdGraffiti)continue;
        const SDL_Rect r=shifted(b.bounds);
        const bool menu=b.key==keyIdHome;
        const float cx=menu ? r.x+r.w+3.f : r.x-3.f,cy=r.y+r.h*0.5f,s=0.85f;
        canvas.paint(cx-5,cy-5,cx+5,cy+5,[&](float px,float py) {
            const float x=(px-cx)/s,y=(py-cy)/s;
            float d=1e9f;
            if(menu) {
                // A title bar over three lines.
                d=std::min(d,box(x,y,-2.6f,-3.6f,2.6f,-1.8f));
                for(float ly:{-0.2f,1.6f,3.4f})d=std::min(d,segment(x,y,-2.3f,ly,2.3f,ly)-0.42f);
            } else {
                // A magnifier: a ring and its handle.
                d=std::min(d,std::fabs(std::hypot(x-0.7f,y+0.7f)-2.3f)-0.55f);
                d=std::min(d,segment(x,y,-0.9f,0.9f,-3.4f,3.4f)-0.7f);
            }
            return canvas.edge(d*s);
        },[&](float,float,Rgb) {return ink;});
    }
    SDL_Rect bar{0,0,0,0};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(!appRow(b))continue;
        const SDL_Rect r=shifted(b.bounds);
        if(b.bounds.w>30) {
            // The bar spans the slim keys.
            if(!bar.w) bar=r;
            const int x1=std::max(bar.x+bar.w,r.x+r.w),y1=std::max(bar.y+bar.h,r.y+r.h);
            bar.x=std::min(bar.x,r.x);bar.y=std::min(bar.y,r.y);bar.w=x1-bar.x;bar.h=y1-bar.y;
        }
    }
    if(bar.w) {
        // The plate reaches from just under the screen to just under the slim keys.
        const SDL_Rect tray{bar.x-6,6,bar.w+12,bar.y+bar.h+4-6};
        const float tc=10;
        auto d=[&](float x,float y) {return deviceRoundedDistance(tray,tc,x,y);};
        const float x0=tray.x-3,y0=tray.y-3,x1=tray.x+tray.w+3,y1=tray.y+tray.h+4;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2-d(x,y-1.5f))/4)*0.35f;},
                     [](float,float,Rgb) {return Rgb{60,58,54};});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float,float y,Rgb) {
            return mix(Rgb{214,212,206},Rgb{150,148,146},clamp01((y-tray.y)/tray.h));
        });
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)+1.4f);},[&](float x,float y,Rgb) {
            return brushed(x,y,tray.y,tray.y+tray.h,Rgb{170,170,172});
        });
        // The slim keys sit in a dark channel along the plate's lower half.
        const SDL_Rect channel{bar.x-2,bar.y-2,bar.w+4,bar.h+4};
        canvas.paint(channel.x-1,channel.y-1,channel.x+channel.w+1,channel.y+channel.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(channel,channel.h*0.5f,x,y));
        },[&](float,float y,Rgb) {return mix(Rgb{70,70,76},Rgb{112,112,118},clamp01((y-channel.y)/channel.h));});
    }
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(!appRow(b) || b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect r=shifted(b.bounds);
        printed(b.icon,r.x+r.w*0.5f,iconY,b.bounds.w<30 ? 0.52f : 0.5f);
    }
    if(up && dn) {
        const SDL_Rect a=shifted(up->bounds);
        const float cx=a.x+a.w*0.5f,cy=iconY-10.2f;
        // Scroll mark: a small up and down triangle.
        canvas.paint(cx-5,cy+4,cx+5,cy+17,[&](float x,float y) {
            const std::array<std::array<float,2>,3> t0{{{cx-3,cy+9},{cx+3,cy+9},{cx,cy+5.4f}}},
                                                    t1{{{cx-3,cy+11.4f},{cx+3,cy+11.4f},{cx,cy+15}}};
            return canvas.edge(std::min(polygon(x,y,t0),polygon(x,y,t1)));
        },[&](float,float,Rgb) {return ink;});
    }
    // Slim keys: silver pills with a pale light line along the middle.
    const SilverKeyLook slim{Rgb{70,70,76},Rgb{236,236,236},Rgb{184,184,188},Rgb{16,16,18},Rgb{170,172,180},
                             ink,ink,1.0f,0.72f};
    auto lightLine=[&](const SDL_Rect& r,float sink,bool held) {
        const float y=r.y+r.h*0.5f+sink,inset=r.h*0.5f+1;
        canvas.paint(r.x,y-2,r.x+r.w,y+2,[&](float x,float yy) {
            return canvas.edge(segment(x,yy,r.x+inset,y,r.x+r.w-inset,y)-0.7f)*(held?0.4f:0.85f);
        },[](float,float,Rgb) {return Rgb{214,232,250};});
    };
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(!appRow(b) || b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect r=shifted(b.bounds);
        const bool held=down(b.key);
        const float corner=deviceButtonCorner(profile,b);
        if(b.bounds.w<30) {
            // Round dimpled key in a dark ring.
            const SDL_Rect dome{r.x+2,r.y+2,r.w-4,r.h-4};
            canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+2,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(r,corner,x,y));
            },[](float,float,Rgb) {return Rgb{84,82,80};});
            paintSilverKey(canvas,dome,dome.w*0.5f,held,b.icon,1,keys,false);
            const float cx=dome.x+dome.w*0.5f,cy=dome.y+dome.h*0.5f+(held?0.7f:0);
            canvas.paint(cx-7,cy-7,cx+7,cy+7,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-5.2f);},
                         [&](float x,float y,Rgb p) {return p*(0.86f+0.1f*clamp01((y-cy+5)/10)+0.02f*(x-cx)/5);});
            canvas.paint(cx-7,cy-7,cx+7,cy+7,[&](float x,float y) {
                return canvas.edge(std::fabs(std::hypot(x-cx,y-cy)-5.4f)-0.3f)*0.6f*clamp01((y-cy)/5);
            },[](float,float,Rgb) {return Rgb{252,252,250};});
            continue;
        }
        paintSilverKey(canvas,r,corner,held,b.icon,1,slim,false);
        lightLine(r,held?0.7f:0,held);
    }
    if(up && dn) {
        // The scroll rocker: one pill split across its middle; a held half sinks and darkens.
        const SDL_Rect a=shifted(up->bounds),b=shifted(dn->bounds);
        // Drawn on the shape the two halves hit-test against.
        const SDL_Rect pill=up->shape.w>0 ? shifted(up->shape) : SDL_Rect{a.x,a.y,a.w,b.y+b.h-a.y};
        const float corner=deviceButtonCorner(profile,*up);
        paintSilverKey(canvas,pill,corner,false,DeviceControlIcon::up,1,slim,false);
        for(int half=0;half<2;++half) {
            if(!down(half ? keyIdDown : keyIdUp))continue;
            const float top=half ? b.y : a.y-2,bottom=half ? b.y+b.h+2 : a.y+a.h;
            canvas.paint(pill.x,top,pill.x+pill.w,bottom,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(pill,corner,x,y)+0.3f);
            },[&](float,float y,Rgb p) {return p*(half ? 0.66f : 0.66f+0.1f*clamp01((y-a.y)/a.h));});
        }
        lightLine(pill,0,false);
        // The split.
        canvas.paint(pill.x,b.y-1,pill.x+pill.w,b.y+1,[&](float x,float y) {
            return canvas.edge(std::fabs(y-b.y)-0.35f)*canvas.edge(deviceRoundedDistance(pill,corner,x,y)+1.5f)*0.7f;
        },[](float,float,Rgb) {return Rgb{90,90,96};});
    }

    // The game controller where the keyboard was.
    if(!sidebar && profile.panelWidth>0)paintClieGamepad(canvas,profile,pressed,DeviceControlSection::below,0,float(profile.width));

    // Keyboard: silver keys with dark legends that light amber while held, blue and red
    // symbols printed on the body under them.
    if(view.keyboard) {
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            if(b.section!=DeviceControlSection::keyboard)continue;
            const int index=b.key-keyIdKeyboard;
            if(index<0 || index>=42)continue;
            paintClieKeyCap(canvas,shifted(b.bounds),deviceButtonCorner(profile,b),down(b.key),tg50Legends[index],caps,
                            capInset,true,tg50Red);
        }
    }

    // The side controls use the same body paint and texture coordinates as the keyboard.
    // Clipped to the tab. Each key's groove and lip reach 2.3 units out, inside its 4 unit margins.
    if(sidebar && view.sideTab && profile.sideTabWidth>0) {
        paintClieJog(canvas,profile,ox,pressed);
    }
}

// CLIE PEG-T415: light silver metal lit from above. Under the LCD a black surround holds the key
// icons printed light, then four wide, flat chrome slats edge to edge round a narrow rocker split
// across its middle, and below it a thin edge with rounded corners. The side tab canvas (sidebar)
// is the same metal beside the LCD, with the Jog Dial and Back. The T615C has the same keys in a
// paler body: the black surround stops at the silkscreen, and a grey housing lip holds dark icons
// over flatter slats.
const Rgb t415Body{186,188,191};
const Rgb t615cBody{202,203,206};
// T600C and T625C: the T615C's bar, the T600C's body dark navy, the T625C's a cooler silver.
const Rgb t600cBody{50,60,98},t625cBody{198,202,208};
// The T615C's bar: the surround stops at the silkscreen and a housing lip holds the keys.
inline bool clieT615cBar(DeviceControlStyle style) {
    return style==DeviceControlStyle::t615c || style==DeviceControlStyle::t600c || style==DeviceControlStyle::t625c ||
           style==DeviceControlStyle::t650c || style==DeviceControlStyle::t675c;
}
inline Rgb clieT415Body(DeviceControlStyle style) {
    if (style == DeviceControlStyle::t650c) return {159,168,182};
    if (style == DeviceControlStyle::t675c) return {206,208,211};
    return style==DeviceControlStyle::t600c ? t600cBody : style==DeviceControlStyle::t625c ? t625cBody
         : style==DeviceControlStyle::t615c ? t615cBody : t415Body;
}
// Window background beside the rounded lower corners.
const Rgb clieBackground{26,26,28};
// Strip row where the black surround below the silkscreen ends, on each style.
inline float clieSurroundBottom(DeviceControlStyle style) {
    return style==DeviceControlStyle::n710c ? 98.f : clieT615cBar(style) ? 2.f
         : style==DeviceControlStyle::sj33 ? 76.f
         : style==DeviceControlStyle::sj22 || style==DeviceControlStyle::sl10 ? 78.f : 84.f;
}
// The strip's lower corners, as round as the surround's so the thin edge under it keeps its width.
constexpr float clieFootRadius=12;
// The T615C's housing lip: its foot's strip row and its grey, darker towards the foot, at strip (x,y).
constexpr float t615cLipBottom=76;
inline Rgb t615cLip(float x,float y) {
    return mix(Rgb{158,159,162},Rgb{140,141,145},clamp01(y/t615cLipBottom))+Rgb{3,3,3}*speckle(x*0.05f,y*1.5f);
}

// The T415 family's brushed metal at strip (x,y), lit from above.
inline Rgb clieT415Metal(Rgb body, float x, float y, float H) {
    const Rgb c=mix(body,body*0.84f,std::pow(clamp01(y/H),1.3f));
    return c+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*5.3f+std::sin(x*0.07f)*1.4f);
}

// Brightness down a T415 chrome slat, t 0 at its top to 1 at its bottom: a shaded top edge, a
// bright upper ridge, a darker step, a bright lower ridge and a dark foot.
float t415Chrome(float t) {
    auto band=[](float t,float a,float b,float soft) {return clamp01((t-a)/soft)*clamp01((b-t)/soft);};
    return 0.22f+0.7f*band(t,0.2f,0.48f,0.06f)*(1-0.25f*(t-0.2f)/0.28f)+0.2f*band(t,0.48f,0.74f,0.05f)
           +0.62f*band(t,0.74f,0.95f,0.05f);
}

void paintT415Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       bool besideTab=false) {
    const float H=profile.height;
    const bool t615c=clieT615cBar(profile.style);
    const Rgb body=clieT415Body(profile.style);
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    // Metal with fine horizontal brushing, lit from above.
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return clieT415Metal(body,x,y,H);
    });
    // The rounded lower corners; beside the side tab the left one is on the tab's canvas.
    paintRoundFoot(canvas,left,right,H,clieFootRadius,clieBackground,!besideTab,true);
    // The black surround carries on from round the LCD and ends in rounded corners, with a
    // bright chamfer on the metal below it. Beside the side tab it runs on into the tab, which
    // rounds the left corner. On the T615C it ends at the silkscreen, and the housing lip below
    // takes its place.
    const int sb0=int(clieSurroundBottom(profile.style));
    const SDL_Rect surround=besideTab && !t615c ? SDL_Rect{ox-40,-20,profile.width+40,sb0+20} : SDL_Rect{ox,-20,profile.width,sb0+20};
    auto ds=[&](float x,float y) {return deviceRoundedDistance(surround,t615c ? 4 : 12,x,y);};
    if(t615c) {
        // Beside the side tab the lip runs on into the tab, which carries it down the column.
        const SDL_Rect lip=besideTab ? SDL_Rect{ox-40,-10,profile.width+37,int(t615cLipBottom)+10}
                                     : SDL_Rect{ox+3,-10,profile.width-6,int(t615cLipBottom)+10};
        auto dl=[&](float x,float y) {return deviceRoundedDistance(lip,12,x,y);};
        canvas.paint(left,0,right,H,[&](float x,float y) {
            return canvas.edge(std::fabs(dl(x,y)-1.2f)-0.8f)*clamp01((y-34)/20);
        },[](float,float,Rgb) {return Rgb{240,241,243};});
        canvas.paint(left,0,right,H,[&](float x,float y) {return canvas.edge(dl(x,y));},[&](float x,float y,Rgb) {
            return t615cLip(x,y);
        });
    } else {
        canvas.paint(left,0,right,H,[&](float x,float y) {
            return canvas.edge(std::fabs(ds(x,y)-1.2f)-0.8f)*clamp01((y-44)/20);
        },[](float,float,Rgb) {return Rgb{236,237,239};});
    }
    canvas.paint(left,0,right,H,[&](float x,float y) {return canvas.edge(ds(x,y));},[&](float x,float y,Rgb) {
        return Rgb{22,22,24}+Rgb{3,3,3}*speckle(x,y);
    });

    // The slat row's well, then each key's icon printed above it, dark on the T615C's lip, light on the
    // T415's black, and the up arrow over the rocker.
    const SDL_Rect row=t615c ? SDL_Rect{ox+3,28,profile.width-6,32} : SDL_Rect{ox+2,31,profile.width-4,46};
    const Rgb print=t615c ? Rgb{44,44,48} : Rgb{196,196,200};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || b.key==keyIdUp || b.key==keyIdDown || b.key==keyIdPower)continue;
        const SDL_Rect k=shifted(b.bounds);
        const float cx=k.x+k.w*0.5f,cy=row.y*0.5f+1,s=1.2f;
        canvas.paint(cx-14,cy-14,cx+14,cy+14,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-cx)/s,(y-cy)/s)*s-0.55f*s);
        },[&](float,float,Rgb) {return print;});
    }
    const float mid=ox+profile.width*0.5f,sb=float(row.y-1);
    const std::array<std::array<float,2>,3> upMark{{{mid-4,sb-3},{mid+4,sb-3},{mid,sb-9}}};
    canvas.paint(mid-6,sb-10,mid+6,sb,[&](float x,float y) {return canvas.edge(polygon(x,y,upMark));},
                 [&](float,float,Rgb) {return print;});

    canvas.paint(row.x,row.y,row.x+row.w,row.y+row.h,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(row,3,x,y));},
                 [](float,float,Rgb) {return Rgb{10,10,11};});
    // A chrome slat or rocker half: horizontal ridges, a cooler tint in the dark steps and a glint
    // towards each end. Held keys sink a little and darken.
    auto chrome=[&](const SDL_Rect& r,float corner,bool held,float y0,float y1) {
        const float sink=held ? 0.8f : 0;
        auto d=[&](float x,float y) {return std::max(deviceRoundedDistance(r,corner,x,y-sink),std::max(y0-y,y-y1));};
        canvas.paint(r.x,y0,r.x+r.w,y1+1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
            const float v=t415Chrome(clamp01((y-sink-r.y)/r.h));
            const float across=(x-r.x)/r.w,glint=0.06f*std::sin(across*3.14159265f*2+0.6f);
            Rgb c=Rgb{238,240,244}*clamp01(v+glint)+Rgb{0,2,6}*(1-v);
            c=mix(c*0.6f,c,clamp01(-d(x,y)/1.5f));
            return held ? c*0.68f : c;
        });
    };
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect k=shifted(b.bounds);
        if (b.key == keyIdPower) {
            paintSilverKey(canvas,k,deviceButtonCorner(profile,b),down(b.key),b.icon,0.65f,clieJogLook,false);
            paintCompactKeySymbol(canvas,k,b.icon,Rgb{65,65,71});
            continue;
        }
        chrome(k,deviceButtonCorner(profile,b),down(b.key),float(k.y)-1,float(k.y+k.h)+1);
    }

    // The rocker: a narrow chrome key between two thin bright posts, rocking at its middle,
    // with a down arrow on the ledge below it.
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
        if(profile.buttons[i].key==keyIdDown)dn=&profile.buttons[i];
    }
    if(!up || !dn)return;
    const SDL_Rect shape=shifted(up->shape),b=shifted(dn->bounds);
    const float split=float(b.y);
    for(float px:{shape.x-2.5f,shape.x+shape.w+2.5f}) {
        canvas.paint(px-2,row.y,px+2,row.y+row.h,[&](float x,float y) {
            return canvas.edge(std::max(std::fabs(x-px)-0.8f,std::fabs(y-row.y-row.h*0.5f)-row.h*0.5f+2));
        },[&](float,float y,Rgb) {return Rgb{220,222,226}*(0.55f+0.45f*t415Chrome(clamp01((y-row.y)/row.h)));});
    }
    chrome(shape,deviceButtonCorner(profile,*up),down(keyIdUp),float(shape.y)-1,split-0.5f);
    chrome(shape,deviceButtonCorner(profile,*up),down(keyIdDown),split+0.5f,float(shape.y+shape.h)+1);
    const float rb=float(row.y+row.h);
    const std::array<std::array<float,2>,3> downMark{{{mid-4,rb+3},{mid+4,rb+3},{mid,rb+8}}};
    canvas.paint(mid-6,rb,mid+6,rb+10,[&](float x,float y) {return canvas.edge(polygon(x,y,downMark));},
                 [&](float,float,Rgb) {return t615c ? Rgb{70,70,74} : Rgb{150,148,146};});
}

// The N710C's light chrome face the keys sit on, shaded under its top edge, at strip (x,y).
constexpr int n710cFaceTop=2,n710cFaceHeight=92;
inline Rgb n710cFace(float x,float y) {
    const float t=clamp01((y-n710cFaceTop)/n710cFaceHeight);
    const Rgb c=mix(Rgb{150,152,158},Rgb{184,186,192},std::sqrt(t))+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f);
    return c*(1-0.12f*clamp01(1-(y-n710cFaceTop)/3));
}

// The N710C's Hold slide filling r (its key's bounds): a recessed plate with a dark slot and a
// light ridged knob, at the top when off and slid down over an amber mark when on.
void paintN710cHold(Canvas& canvas, SDL_Rect r, bool on) {
    const float cx=r.x+r.w*0.5f;
    const SDL_Rect plate{r.x+1,r.y+1,r.w-2,r.h-2};
    const SDL_Rect slot{int(cx-5),r.y+4,10,r.h-8};
    const SDL_Rect knob{int(cx-10),on ? r.y+r.h-4-11 : r.y+4,20,11};
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(plate,6,x,y));},
                 [&](float,float y,Rgb) {return mix(Rgb{34,34,38},Rgb{58,60,64},clamp01((y-plate.y)/plate.h));});
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(plate,6,x,y)+0.5f)-0.6f);
    },[&](float,float y,Rgb) {return mix(Rgb{20,20,22},Rgb{150,152,158},clamp01((y-plate.y)/plate.h));});
    canvas.paint(slot.x-1,slot.y-1,slot.x+slot.w+1,slot.y+slot.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(slot,3,x,y));
    },[](float,float,Rgb) {return Rgb{12,12,14};});
    if(on) {
        canvas.paint(slot.x,slot.y,slot.x+slot.w,slot.y+6,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(SDL_Rect{slot.x+2,slot.y+1,slot.w-4,4},1.5f,x,y));
        },[](float,float,Rgb) {return Rgb{226,146,44};});
    }
    canvas.paint(knob.x-1,knob.y-1,knob.x+knob.w+1,knob.y+knob.h+1,
                 [&](float x,float y) {return canvas.edge(deviceRoundedDistance(knob,3,x,y));},[&](float x,float y,Rgb) {
        const Rgb c=mix(Rgb{240,240,244},Rgb{150,152,158},clamp01((y-knob.y)/knob.h));
        const bool ridge=std::fmod(y-knob.y,2.6f)<0.9f && y>knob.y+2 && y<knob.y+knob.h-2 && std::fabs(x-cx)<6.5f;
        return c*(ridge ? 0.72f : 1.f)*(on ? 0.85f : 1.f);
    });
}

// T415, T6xxC, N710C and SJ22 side tab beside the silkscreen and strip, in side tab units, one
// surface down to the strip's foot under one rounded bottom corner: the T415's, N710C's and SJ22's
// black body with the silkscreen's dark top edge, then the strip's metal foot; the T6xxC's metal
// side frame. stripTop is the strip's top on this canvas and k its window pixels per strip
// unit. hold draws the N710C's Hold slide under Back.
// CLIE PEG-N710C: satin silver lit from above. Under the silkscreen the black surround (as on the
// T415, ending at strip row 98) holds, right under the silkscreen, a light chrome face with four oval
// silver keys in dark rings round an hourglass rocker, and below it a thin edge with rounded
// corners. The side tab canvas (sidebar) is the same metal
// beside the LCD, with the headphone and remote jack above the Jog Dial and the Hold slide below
// Back.
const Rgb n710cBody{198,200,204};

void paintN710cControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                        bool besideTab=false) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return clieT415Metal(n710cBody,x,y,H);
    });
    paintRoundFoot(canvas,left,right,H,clieFootRadius,clieBackground,!besideTab,true);
    // The black surround from round the silkscreen, rounded at its foot, with a bright chamfer.
    const int sb0=int(clieSurroundBottom(profile.style));
    const SDL_Rect surround=besideTab ? SDL_Rect{ox-40,-20,profile.width+40,sb0+20} : SDL_Rect{ox,-20,profile.width,sb0+20};
    auto ds=[&](float x,float y) {return deviceRoundedDistance(surround,12,x,y);};
    canvas.paint(left,0,right,H,[&](float x,float y) {
        return canvas.edge(std::fabs(ds(x,y)-1.2f)-0.8f)*clamp01((y-52)/20);
    },[](float,float,Rgb) {return Rgb{240,241,243};});
    canvas.paint(left,0,right,H,[&](float x,float y) {return canvas.edge(ds(x,y));},[&](float x,float y,Rgb) {
        return Rgb{20,20,22}+Rgb{3,3,3}*speckle(x,y);
    });
    // The light chrome face the keys sit on, shaded under its top edge.
    // Beside the side tab it runs on into the tab, which carries it up the column.
    const SDL_Rect well=besideTab ? SDL_Rect{ox-40,n710cFaceTop,profile.width+34,n710cFaceHeight}
                                  : SDL_Rect{ox+6,n710cFaceTop,profile.width-12,n710cFaceHeight};
    canvas.paint(well.x,well.y,well.x+well.w,well.y+well.h,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(well,8,x,y));
    },[&](float x,float y,Rgb) {return n710cFace(x,y);});

    // Oval keys in dark rings, with blue icons.
    const SilverKeyLook keys{Rgb{18,18,20},Rgb{238,240,244},Rgb{168,172,180},Rgb{16,16,18},Rgb{110,112,118},
                             Rgb{64,74,170},Rgb{44,52,130},1.0f,0.7f,0.3f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect r=shifted(b.bounds);
        const SDL_Rect collar{r.x-3,r.y-3,r.w+6,r.h+6};
        canvas.paint(collar.x-1,collar.y-1,collar.x+collar.w+1,collar.y+collar.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(collar,collar.h*0.5f,x,y));
        },[&](float,float y,Rgb) {
            return mix(Rgb{40,40,46},Rgb{92,94,100},clamp01((y-collar.y)/collar.h));
        });
        paintSilverKey(canvas,r,r.h*0.5f,down(b.key),b.icon,0.85f,keys);
    }

    // The rocker: an hourglass of chrome split at its waist, an arrow on each half; a held half
    // darkens.
    const DeviceButton* up=nullptr;
    for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
    if(!up)return;
    const SDL_Rect shape=shifted(up->shape);
    const float x0=shape.x,x1=shape.x+shape.w,y0=shape.y,y1=shape.y+shape.h,ym=y0+shape.h*0.5f,pinch=7;
    for(int half=0;half<2;++half) {
        const std::array<std::array<float,2>,4> part=half
            ? std::array<std::array<float,2>,4>{{{x0+pinch,ym+0.7f},{x1-pinch,ym+0.7f},{x1,y1},{x0,y1}}}
            : std::array<std::array<float,2>,4>{{{x0,y0},{x1,y0},{x1-pinch,ym-0.7f},{x0+pinch,ym-0.7f}}};
        const bool held=down(half ? keyIdDown : keyIdUp);
        const float a=half ? ym : y0,b=half ? y1 : ym;
        canvas.paint(x0-1,a-1,x1+1,b+1,[&](float x,float y) {return canvas.edge(polygon(x,y,part)+0.3f);},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-a)/(b-a)),v=half ? 0.35f+0.6f*t415Chrome(t*0.5f+0.45f) : 0.4f+0.6f*t415Chrome(t*0.55f);
            Rgb c=Rgb{236,238,242}*v;
            c=mix(c*0.62f,c,clamp01(-polygon(x,y,part)/1.6f));
            return held ? c*0.66f : c;
        });
        const float cy=half ? ym+(y1-ym)*0.5f+1 : y0+(ym-y0)*0.5f-1,dir=half ? 1.f : -1.f,sink=held ? 0.7f : 0;
        const float mx=x0+shape.w*0.5f;
        canvas.paint(x0,a,x1,b,[&](float x,float y) {
            y-=sink;
            return canvas.edge(std::min(segment(x,y,mx-5,cy-dir*2.4f,mx,cy+dir*2.4f),
                                        segment(x,y,mx+5,cy-dir*2.4f,mx,cy+dir*2.4f))-0.8f);
        },[&](float,float,Rgb) {return Rgb{40,44,56};});
    }
}

// A rocker split across its middle: a held half sinks and darkens, each half with a chevron. pinch
// narrows the waist into an hourglass (0 for a plain rounded key); faces run from top to bottom.
void paintSplitRocker(Canvas& canvas, const SDL_Rect& shape, float corner, float pinch, bool upHeld, bool downHeld,
                      Rgb faceTop, Rgb faceBottom, Rgb chevron, float held=0.68f) {
    const float x0=shape.x,x1=shape.x+shape.w,y0=shape.y,y1=shape.y+shape.h,ym=y0+shape.h*0.5f,mx=x0+shape.w*0.5f;
    const std::array<std::array<float,2>,6> hourglass{{{x0,y0},{x1,y0},{x1-pinch,ym},{x1,y1},{x0,y1},{x0+pinch,ym}}};
    auto whole=[&](float x,float y) {
        return pinch>0 ? std::max(polygon(x,y,hourglass),deviceRoundedDistance(shape,corner,x,y))
                       : deviceRoundedDistance(shape,corner,x,y);
    };
    for(int half=0;half<2;++half) {
        const bool down=half ? downHeld : upHeld;
        const float sink=down ? 0.7f : 0,a=half ? ym : y0,b=half ? y1 : ym;
        auto d=[&](float x,float y) {return std::max(whole(x,y-sink),half ? ym+0.7f-y : y-ym+0.7f);};
        canvas.paint(x0-1,a-1,x1+1,b+2,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-y0)/(y1-y0));
            Rgb c=mix(faceTop,faceBottom,t);
            // A soft sheen along each half's upper part, darker into the seam and the edges.
            c=c*(1+0.1f*clamp01(1-std::fabs(y-(a+(b-a)*0.35f))/((b-a)*0.4f)));
            c=mix(c*0.7f,c,clamp01(-d(x,y)/1.8f));
            return down ? c*held : c;
        });
        const float cy=half ? ym+(y1-ym)*0.5f : y0+(ym-y0)*0.5f,dir=half ? 1.f : -1.f,w=std::min(5.f,shape.w*0.14f);
        canvas.paint(x0,a,x1,b,[&](float x,float y) {
            y-=sink;
            return canvas.edge(std::min(segment(x,y,mx-w,cy-dir*w*0.5f,mx,cy+dir*w*0.5f),
                                        segment(x,y,mx+w,cy-dir*w*0.5f,mx,cy+dir*w*0.5f))-0.8f);
        },[&](float,float,Rgb) {return down ? chevron*0.8f : chevron;});
    }
}

// CLIE PEG-S300, S320, S360, N600C and N610C: oval keys in dark collars either side of a split
// rocker. The S3xx have a raised plate under the silkscreen with the keys in a band with rounded
// ends; the N6xx have the screen glass running on as a navy band, then a chrome band holding the
// keys. The side tab canvas (sidebar) is the body beside the LCD with the Jog Dial and Back.
struct ClieOvalLook {
    Rgb body, plate;
    SilverKeyLook keys;
    Rgb collarTop, collarBottom, rockerTop, rockerBottom, chevron;
    // The S300's tall pill rocker in place of the hourglass.
    bool pill;
};
const SilverKeyLook clieOvalSilverKeys{Rgb{18,18,20},Rgb{238,240,244},Rgb{168,172,180},Rgb{16,16,18},Rgb{110,112,118},
                                       Rgb{64,74,170},Rgb{44,52,130},1.0f,0.7f,0.3f};
// S300: slate blue-violet, its keys and rocker the body's colour, the icons pale.
const ClieOvalLook clieS300Look{Rgb{74,80,110},Rgb{88,94,126},
                                SilverKeyLook{Rgb{22,24,34},Rgb{124,130,162},Rgb{70,76,104},Rgb{12,12,16},Rgb{120,126,156},
                                              Rgb{222,226,238},Rgb{170,174,190},1.0f,0.7f,0.3f},
                                Rgb{26,28,40},Rgb{60,64,86},Rgb{128,134,164},Rgb{72,78,106},Rgb{216,220,232},true};
// S320: satin silver. S360: a lighter, plainer silver.
const ClieOvalLook clieS320Look{Rgb{180,182,188},Rgb{204,206,212},clieOvalSilverKeys,Rgb{40,40,46},Rgb{92,94,100},
                                Rgb{238,240,244},Rgb{150,154,162},Rgb{40,44,56},false};
const ClieOvalLook clieS360Look{Rgb{194,196,200},Rgb{214,216,220},clieOvalSilverKeys,Rgb{40,40,46},Rgb{92,94,100},
                                Rgb{240,242,246},Rgb{154,158,166},Rgb{40,44,56},false};
// N610C: silver with a lavender cast.
const ClieOvalLook clieN610cLook{Rgb{186,186,204},Rgb{206,206,220},clieOvalSilverKeys,Rgb{40,40,48},Rgb{92,94,104},
                                 Rgb{240,242,246},Rgb{150,152,164},Rgb{40,44,56},false};

inline bool clieOvalStyle(DeviceControlStyle style) {
    return style==DeviceControlStyle::clieS300 || style==DeviceControlStyle::clieS320 ||
           style==DeviceControlStyle::clieS360 || style==DeviceControlStyle::n610c;
}
inline const ClieOvalLook& clieOvalLook(DeviceControlStyle style) {
    return style==DeviceControlStyle::clieS300 ? clieS300Look : style==DeviceControlStyle::clieS360 ? clieS360Look
         : style==DeviceControlStyle::n610c ? clieN610cLook : clieS320Look;
}
// The S3xx's raised plate under the silkscreen, strip rows, ending at clieColumnFoot, and its colour at
// strip (x,y), shaded under its top edge.
constexpr int clieS3xxPlateTop=3,clieS3xxPlateHeight=86;
inline Rgb clieS3xxPlate(const ClieOvalLook& look, float x, float y) {
    const float t=clamp01((y-clieS3xxPlateTop)/clieS3xxPlateHeight);
    Rgb c=mix(look.plate*1.04f,look.plate*0.9f,t)+Rgb{3,3,3}*speckle(x*0.05f,y*1.5f);
    return c*(1-0.12f*clamp01(1-(y-clieS3xxPlateTop)/3));
}

void paintClieOvalControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                           bool besideTab=false) {
    const ClieOvalLook& look=clieOvalLook(profile.style);
    const bool n6=profile.style==DeviceControlStyle::n610c;
    const Rgb body=look.body;
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return clieT415Metal(body,x,y,H);
    });
    paintRoundFoot(canvas,left,right,H,clieFootRadius,clieBackground,!besideTab,true);
    const float mid=ox+profile.width*0.5f;
    SDL_Rect band;
    if(n6) {
        // The chrome band the keys sit in.
        band=SDL_Rect{ox+20,9,profile.width-40,56};
        auto db=[&](float x,float y) {return deviceRoundedDistance(band,6,x,y);};
        canvas.paint(band.x-2,band.y-2,band.x+band.w+2,band.y+band.h+3,[&](float x,float y) {
            return canvas.edge(std::fabs(db(x,y)-0.9f)-0.6f);
        },[&](float,float y,Rgb) {return mix(Rgb{100,100,110},Rgb{246,246,250},clamp01((y-band.y)/band.h*1.4f-0.2f));});
        canvas.paint(band.x,band.y,band.x+band.w,band.y+band.h,[&](float x,float y) {return canvas.edge(db(x,y));},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-band.y)/band.h);
            const float v=0.62f+0.3f*std::sin(t*3.14159265f)-0.18f*clamp01(1-t*6)+0.04f*speckle(x*0.04f,y*2);
            const float e=std::fabs(x-mid)/(band.w*0.5f);
            return Rgb{226,226,236}*clamp01(v)*(1-0.15f*std::pow(e,4.f));
        });
    } else {
        // The glass's lower edge, then the raised plate under it and the band the keys sit in.
        canvas.paint(left,0,right,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{44,46,52};});
        // Beside the jog column the plate runs on into it.
        const SDL_Rect plate=besideTab ? SDL_Rect{ox-40,clieS3xxPlateTop,profile.width+32,clieS3xxPlateHeight}
                                       : SDL_Rect{ox+8,clieS3xxPlateTop,profile.width-16,clieS3xxPlateHeight};
        auto dp=[&](float x,float y) {return deviceRoundedDistance(plate,14,x,y);};
        canvas.paint(plate.x-2,plate.y-1,plate.x+plate.w+2,plate.y+plate.h+3,[&](float x,float y) {
            return canvas.edge(std::fabs(dp(x,y)-0.8f)-0.7f)*clamp01((y-plate.y-plate.h*0.6f)/8);
        },[&](float,float,Rgb) {return body*0.6f;});
        canvas.paint(plate.x,plate.y,plate.x+plate.w,plate.y+plate.h,[&](float x,float y) {return canvas.edge(dp(x,y));},
                     [&](float x,float y,Rgb) {return clieS3xxPlate(look,x,y);});
        canvas.paint(plate.x,plate.y,plate.x+plate.w,plate.y+6,[&](float x,float y) {
            return canvas.edge(std::fabs(dp(x,y)+1.4f)-0.5f)*0.6f;
        },[&](float,float,Rgb) {return look.plate*1.18f;});
        band=SDL_Rect{ox+30,26,profile.width-60,54};
        auto db=[&](float x,float y) {return deviceRoundedDistance(band,band.h*0.5f,x,y);};
        canvas.paint(band.x-2,band.y-2,band.x+band.w+2,band.y+band.h+3,[&](float x,float y) {
            return canvas.edge(std::fabs(db(x,y)-0.9f)-0.6f);
        },[&](float,float y,Rgb) {return y>band.y+band.h*0.5f ? look.plate*1.2f : look.plate*0.62f;});
        canvas.paint(band.x,band.y,band.x+band.w,band.y+band.h,[&](float x,float y) {return canvas.edge(db(x,y));},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-band.y)/band.h);
            return mix(look.plate*0.8f,look.plate*0.95f,std::sqrt(t))+Rgb{3,3,3}*speckle(x*0.05f,y*1.5f);
        });
    }
    // Oval keys in dark collars.
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect r=shifted(b.bounds);
        const SDL_Rect collar{r.x-3,r.y-3,r.w+6,r.h+6};
        canvas.paint(collar.x-1,collar.y-1,collar.x+collar.w+1,collar.y+collar.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(collar,collar.h*0.5f,x,y));
        },[&](float,float y,Rgb) {return mix(look.collarTop,look.collarBottom,clamp01((y-collar.y)/collar.h));});
        paintSilverKey(canvas,r,r.h*0.5f,down(b.key),b.icon,0.85f,look.keys);
    }
    const DeviceButton* up=nullptr;
    for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
    if(!up)return;
    SDL_Rect shape=shifted(up->shape);
    if(look.pill) {
        // The S300's rocker: a tall narrow pill in a dark ring.
        shape={int(mid)-11,shape.y-2,22,shape.h+4};
        const SDL_Rect ringRect{shape.x-3,shape.y-3,shape.w+6,shape.h+6};
        canvas.paint(ringRect.x-1,ringRect.y-1,ringRect.x+ringRect.w+1,ringRect.y+ringRect.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(ringRect,ringRect.w*0.5f,x,y));
        },[&](float,float y,Rgb) {return mix(look.collarTop,look.collarBottom,clamp01((y-ringRect.y)/ringRect.h));});
        paintSplitRocker(canvas,shape,shape.w*0.5f,0,down(keyIdUp),down(keyIdDown),look.rockerTop,look.rockerBottom,look.chevron);
    } else {
        paintSplitRocker(canvas,shape,3,7,down(keyIdUp),down(keyIdDown),look.rockerTop,look.rockerBottom,look.chevron,0.66f);
    }
}

// CLIE PEG-SJ22: the black face carries on from round the screen under the silkscreen and keys,
// ending in rounded corners over a silver lip. Four flat light grey keys with dark printed icons
// in a dark row either side of a square rocker in a silver housing. The side tab canvas (sidebar)
// is the black face beside the LCD, its silver rim at the left edge.
// CLIE PEG-SL10: the same face and lip, with its own key row (paintSl10Keys).
const Rgb sj22Body{172,174,178},sl10Body{164,166,170};
inline Rgb clieBlackFaceBody(DeviceControlStyle style,float x,float y,float H) {
    const Rgb b=style==DeviceControlStyle::sj33 ? Rgb{56,66,93}
                : style==DeviceControlStyle::sl10 ? sl10Body : sj22Body;
    return mix(b,b*0.8f,std::pow(clamp01(y/H),1.3f))+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f);
}

// The SL10's key row on the black face: two pill troughs each holding a pair of black keys split
// by a thin gap, round at their outer ends, either side of a rounded square rocker in its own
// trough. Each trough has a raised dark grey rim, lit along its top. The keys are glossy black with a
// lit top edge and light grey icons; the rocker carries a grey up triangle over a bar.
void paintSl10Keys(Canvas& canvas, const DeviceControlProfile& profile, int ox, DeviceKeyMask pressed) {
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const SDL_Rect troughs[]={{ox+6,35,108,36},{ox+206,35,108,36},{ox+131,35,58,38}};
    const float radii[]={18,18,11};
    for(int i=0;i<3;++i) {
        const SDL_Rect& t=troughs[i];
        auto d=[&](float x,float y) {return deviceRoundedDistance(t,radii[i],x,y);};
        canvas.paint(t.x-3,t.y-3,t.x+t.w+3,t.y+t.h+3,[&](float x,float y) {return canvas.edge(d(x,y)-1.8f);},
                     [&](float x,float y,Rgb) {
            const float u=clamp01((y-t.y+2)/(t.h+4));
            return mix(Rgb{92,94,100},Rgb{42,44,48},u)+Rgb{3,3,3}*speckle(x,y);
        });
        canvas.paint(t.x,t.y,t.x+t.w,t.y+t.h,[&](float x,float y) {return canvas.edge(d(x,y));},
                     [](float,float,Rgb) {return Rgb{7,7,8};});
    }
    // A black cap at distance d, lit along its top edge, darker when held.
    auto cap=[&](float x,float y,float dist,float y0,float h,bool held) {
        const float t=clamp01((y-y0)/h);
        Rgb c=mix(Rgb{40,40,44},Rgb{14,14,16},std::sqrt(t));
        c=c+Rgb{40,40,44}*clamp01(1-(y-y0)/2.5f)*clamp01(-dist/0.8f);
        c=mix(c*0.6f,c,clamp01(-dist/1.4f));
        (void)x;
        return held ? c*0.55f : c;
    };
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect r{b.bounds.x+ox,b.bounds.y,b.bounds.w,b.bounds.h};
        const SDL_Rect& t=r.x<troughs[0].x+troughs[0].w ? troughs[0] : troughs[1];
        const SDL_Rect inner{t.x+3,t.y+3,t.w-6,t.h-6};
        const float divide=t.x+t.w*0.5f;
        const bool leftKey=r.x+r.w*0.5f<divide,held=down(b.key);
        const float sink=held ? 0.6f : 0;
        auto d=[&](float x,float y) {
            const float half=leftKey ? x-(divide-1) : (divide+1)-x;
            return std::max(deviceRoundedDistance(inner,inner.h*0.5f,x,y-sink),half);
        };
        canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+2,[&](float x,float y) {return canvas.edge(d(x,y));},
                     [&](float x,float y,Rgb) {return cap(x,y,d(x,y),r.y+sink,r.h,held);});
        const float cx=r.x+r.w*0.5f+(leftKey ? 2.f : -2.f),cy=r.y+r.h*0.5f+sink,s=1.05f;
        canvas.paint(cx-13,cy-13,cx+13,cy+13,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-cx)/s,(y-cy)/s)*s-0.5f*s);
        },[&](float,float,Rgb) {return held ? Rgb{140,142,146} : Rgb{200,202,206};});
    }
    const DeviceButton* up=nullptr;
    for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
    if(!up)return;
    const SDL_Rect shape{up->shape.x+ox,up->shape.y,up->shape.w,up->shape.h};
    const bool upHeld=down(keyIdUp),downHeld=down(keyIdDown);
    const float mid=shape.y+shape.h*0.5f,corner=deviceButtonCorner(profile,*up);
    // A held half sinks: its side of the cap darkens.
    auto d=[&](float x,float y) {return deviceRoundedDistance(shape,corner,x,y);};
    canvas.paint(shape.x-1,shape.y-1,shape.x+shape.w+1,shape.y+shape.h+2,[&](float x,float y) {return canvas.edge(d(x,y));},
                 [&](float x,float y,Rgb) {
        const bool held=y<mid ? upHeld : downHeld;
        return cap(x,y,d(x,y),float(shape.y),float(shape.h),held);
    });
    const float cx=shape.x+shape.w*0.5f;
    const std::array<std::array<float,2>,3> tri{{{cx-6,mid-3},{cx+6,mid-3},{cx,mid-9}}};
    canvas.paint(cx-8,mid-11,cx+8,mid-1,[&](float x,float y) {return canvas.edge(polygon(x,y,tri)-0.2f);},
                 [&](float,float,Rgb) {return upHeld ? Rgb{110,112,116} : Rgb{160,162,168};});
    canvas.paint(cx-8,mid+3,cx+8,mid+9,[&](float x,float y) {return canvas.edge(segment(x,y,cx-6,mid+6,cx+6,mid+6)-0.8f);},
                 [&](float,float,Rgb) {return downHeld ? Rgb{110,112,116} : Rgb{160,162,168};});
}

void paintSj22Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       bool besideTab=false) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    const Rgb face{22,22,24};
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return clieBlackFaceBody(profile.style,x,y,H);
    });
    paintRoundFoot(canvas,left,right,H,clieFootRadius,clieBackground,!besideTab,true);
    const int sb0=int(clieSurroundBottom(profile.style));
    const SDL_Rect surround=besideTab ? SDL_Rect{ox-40,-20,profile.width+40,sb0+20} : SDL_Rect{ox,-20,profile.width,sb0+20};
    auto ds=[&](float x,float y) {return deviceRoundedDistance(surround,8,x,y);};
    canvas.paint(left,0,right,H,[&](float x,float y) {
        return canvas.edge(std::fabs(ds(x,y)-1.2f)-0.8f)*clamp01((y-50)/20);
    },[](float,float,Rgb) {return Rgb{236,237,239};});
    canvas.paint(left,0,right,H,[&](float x,float y) {return canvas.edge(ds(x,y));},[&](float x,float y,Rgb) {
        return face+Rgb{3,3,3}*speckle(x,y);
    });
    if(profile.style==DeviceControlStyle::sl10) {
        paintSl10Keys(canvas,profile,ox,pressed);
        return;
    }
    // The keys' dark row, a little lighter than the face at its rim.
    const SDL_Rect row{ox+8,35,profile.width-16,32};
    canvas.paint(row.x-2,row.y-2,row.x+row.w+2,row.y+row.h+2,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(row,6,x,y)-0.6f)-0.5f);
    },[](float,float,Rgb) {return Rgb{70,72,78};});
    canvas.paint(row.x,row.y,row.x+row.w,row.y+row.h,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(row,6,x,y));},
                 [](float,float,Rgb) {return Rgb{10,10,11};});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect r=shifted(b.bounds);
        const bool held=down(b.key);
        const float sink=held ? 0.6f : 0,corner=deviceButtonCorner(profile,b);
        auto d=[&](float x,float y) {return deviceRoundedDistance(SDL_Rect{r.x+1,r.y+1,r.w-2,r.h-2},corner,x,y-sink);};
        canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+2,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-r.y-sink)/r.h);
            Rgb c=mix(Rgb{206,208,212},Rgb{150,152,158},t*t)+Rgb{14,14,14}*clamp01(1-std::fabs(t-0.25f)*5);
            c=mix(c*0.7f,c,clamp01(-d(x,y)/1.6f));
            return held ? c*0.7f : c;
        });
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f+sink,s=0.95f;
        canvas.paint(cx-13,cy-13,cx+13,cy+13,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-cx)/s,(y-cy)/s)*s-0.6f*s);
        },[&](float,float,Rgb) {return held ? Rgb{40,42,46} : Rgb{28,30,34};});
    }
    const DeviceButton* up=nullptr;
    for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
    if(!up)return;
    const SDL_Rect shape=shifted(up->shape);
    // The silver housing round the rocker, deeper below it.
    const SDL_Rect housing{shape.x-4,shape.y-4,shape.w+8,shape.h+12};
    auto dh=[&](float x,float y) {return deviceRoundedDistance(housing,8,x,y);};
    canvas.paint(housing.x-1,housing.y-1,housing.x+housing.w+1,housing.y+housing.h+1,[&](float x,float y) {
        return canvas.edge(dh(x,y));
    },[&](float x,float y,Rgb) {
        const float t=clamp01((y-housing.y)/housing.h);
        return mix(Rgb{214,216,220},Rgb{130,132,138},t)+Rgb{3,3,3}*speckle(x*0.05f,y*1.5f);
    });
    canvas.paint(housing.x,shape.y+shape.h+1,housing.x+housing.w,housing.y+housing.h,[&](float x,float y) {
        return canvas.edge(std::max(std::fabs(y-shape.y-shape.h-4.5f)-0.5f,std::fabs(x-housing.x-housing.w*0.5f)-6));
    },[](float,float,Rgb) {return Rgb{60,62,68};});
    paintSplitRocker(canvas,shape,deviceButtonCorner(profile,*up),0,down(keyIdUp),down(keyIdDown),
                     Rgb{210,212,216},Rgb{156,158,164},Rgb{40,42,48},0.7f);
}

Rgb upstreamBMetal(DeviceControlStyle style) {
    switch (style) {
        case DeviceControlStyle::handera330: return {118,114,106};
        case DeviceControlStyle::legendP168: return {193,199,213};
        case DeviceControlStyle::nr70: return {200,202,206};
        case DeviceControlStyle::sj33: return {68,83,125};
        default: return {151,156,167};
    }
}

void paintUpstreamBControls(Canvas& canvas, const DeviceControlProfile& profile, int width,
                           DeviceKeyMask pressed, DeviceStick stick) {
    const float height = profile.height;
    const int offset = (width - profile.width) / 2;
    const auto style = profile.style;
    const bool handera = style == DeviceControlStyle::handera330;
    const bool redwood = style == DeviceControlStyle::nr70;
    const bool tungsten = style == DeviceControlStyle::tungstenW;
    const Rgb metal = upstreamBMetal(style);
    canvas.paint(0,0,width,height,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb colour = clieT415Metal(metal,x,y,height);
        if (handera) {
            const float cx = x < width/2 ? 0.f : float(width);
            const float edge = std::hypot((x-cx)*0.78f,(y-45)*1.45f);
            if (edge < 71) {
                const float d = std::hypot(std::remainder(x,4.6f),std::remainder(y,4.6f));
                colour = colour * (0.74f + 0.25f * clamp01((d-0.6f)/0.8f));
            }
        }
        if (redwood && y < 32)
            colour = mix(Rgb{133,139,145},Rgb{228,230,232},std::sin(clamp01(y/32)*3.14159265f));
        if (redwood && y > 103) colour = colour * 0.87f;
        if (tungsten && y > 145) colour = colour * (1.f - 0.18f * clamp01((y-145)/60));
        return colour;
    });
    paintRoundFoot(canvas,0,width,height,tungsten ? 21.f : 11.f,clieBackground,true,true);
    const SilverKeyLook silver{Rgb{74,78,87},Rgb{235,239,245},Rgb{177,184,195},Rgb{9,11,15},
                               Rgb{214,222,231},Rgb{42,49,61},Rgb{22,32,48},1.3f,0.8f};
    const SilverKeyLook graphite{Rgb{89,84,77},Rgb{54,51,47},Rgb{29,27,25},Rgb{11,10,10},
                                 Rgb{100,96,86},Rgb{233,232,221},Rgb{255,208,120},1.3f,0.8f};
    auto held = [&](KeyId key) { return bool(pressed & deviceKeyBit(key)); };
    for (size_t i = 0; i < profile.count; ++i) {
        const auto& button = profile.buttons[i];
        if (button.section == DeviceControlSection::sideTab) continue;
        if (deviceNavigatorButton(profile,button)) continue;
        SDL_Rect cap = button.bounds;
        cap.x += offset;
        const bool down = held(button.key) || (tungsten && button.key == keyIdHome && held(tungstenWKey(27)));
        const auto& look = handera ? graphite : silver;
        const bool legend = button.icon == DeviceControlIcon::legend;
        const bool symbol = button.key == keyIdUp || button.key == keyIdDown || button.key == keyIdPower;
        paintSilverKey(canvas,cap,deviceButtonCorner(profile,button),down,button.icon,
                       cap.h > 23 ? 0.89f : 0.67f,look,!legend && !symbol);
        if (symbol) paintCompactKeySymbol(canvas,cap,button.icon,down ? look.inkHeld : look.ink);
        if (legend) {
            const float cx = cap.x + cap.w * 0.5f, cy = cap.y + cap.h * 0.5f + (down ? 1.f : 0.f);
            const auto n = std::strlen(button.label);
            const float scale = std::min(n == 1 ? 1.5f : 0.95f,(cap.w-4)/tg50TextWidth(button.label,1));
            const bool digits = (tungsten && cap.y == 8) || (redwood && cap.y == 109);
            canvas.paint(cap.x,cap.y,cap.x+cap.w,cap.y+cap.h,[&](float x,float y) {
                return canvas.edge(tg50TextDistance(button.label,x-cx,y-cy+3*scale-(digits ? 3.f : 0.f),scale)-0.6f);
            },[&](float,float,Rgb) {return down ? Rgb{117,66,26} : Rgb{37,44,58};});
            if (digits) {
                const int first = tungsten ? 18 : 12;
                const int pitch = tungsten ? 29 : 30;
                const char digit[]{char('0'+((button.bounds.x-first)/pitch+1)%10),0};
                canvas.paint(cap.x,cap.y,cap.x+cap.w,cap.y+cap.h,[&](float x,float y) {
                    return canvas.edge(tg50TextDistance(digit,x-cx,y-cap.y-3,0.74f)-0.48f);
                },[](float,float,Rgb) {return Rgb{53,77,126};});
            }
        }
    }
    if (tungsten && stick.lampShown) {
        const Rgb lamp = stick.lamp == 1 ? Rgb{66,222,129} : stick.lamp == 2 ? Rgb{234,74,65} : Rgb{44,53,61};
        const SDL_Rect lens{width-12,87,6,20};
        canvas.paint(width-13,86,width-5,108,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(lens,3,x,y));
        },[&](float,float,Rgb) {return lamp;});
    }
    if (tungsten) {
        if (held(tungstenWKey(7))) pressed |= deviceKeyBit(keyIdSelect);
        if (held(tungstenWKey(45))) pressed |= deviceKeyBit(keyIdLeft);
        if (held(tungstenWKey(46))) pressed |= deviceKeyBit(keyIdRight);
        paintNavigator(canvas,profile,offset,pressed,{
            Rgb{55,62,76},Rgb{248,249,253},Rgb{143,152,169},Rgb{171,181,198},
            Rgb{236,241,247},Rgb{255,255,255},6,0.35f,0.14f,0.7f,
            Rgb{58,61,69},Rgb{234,237,243},Rgb{160,169,186},Rgb{255,255,255}});
    }
}

// Acer s11: brushed silver, lit from above. Four flat wide pill keys in a shallow V either side of
// a tall rocker split across its middle, each in a thin dark groove; the chin rolls under to
// rounded corners.
const Rgb acerS11Body{192,194,198};

void paintAcerS11Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const Rgb body=acerS11Body;
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    canvas.paint(0,0,width,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.04f,body*0.8f,std::pow(y/H,1.2f));
        c=c+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*5.3f+std::sin(x*0.07f)*1.4f);
        const float t=std::fabs(x-width*0.5f)/(width*0.5f);
        return c*(1-0.16f*t*t);
    });
    // The silkscreen window's lower edge.
    canvas.paint(0,0,width,4,[&](float,float y) {return canvas.edge(y-1.4f);},[](float,float,Rgb) {return Rgb{70,72,78};});
    canvas.paint(0,0,width,6,[&](float,float y) {return canvas.edge(std::fabs(y-2.6f)-1)*0.8f;},
                 [](float,float,Rgb) {return Rgb{232,234,238};});
    paintPalmFoot(canvas,width,H-28,H,palmBox(width,H,22),12,body*1.2f,0.3f);
    const SilverKeyLook keys{Rgb{84,86,92},Rgb{240,241,244},Rgb{186,188,194},Rgb{10,10,10},Rgb{236,238,242},
                             Rgb{72,76,88},Rgb{52,56,66},1.4f,0.76f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key==keyIdUp || b.key==keyIdDown)continue;
        const SDL_Rect r=shifted(b.bounds);
        const SDL_Rect cap{r.x+2,r.y+2,r.w-4,r.h-4};
        paintSilverKey(canvas,cap,cap.h*0.5f,down(b.key),b.icon,0.8f,keys);
    }
    const DeviceButton* up=nullptr;
    for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==keyIdUp)up=&profile.buttons[i];
    if(!up)return;
    const SDL_Rect shape=shifted(up->shape);
    const SDL_Rect inner{shape.x+2,shape.y+2,shape.w-4,shape.h-4};
    const float corner=deviceButtonCorner(profile,*up);
    canvas.paint(shape.x-1,shape.y-1,shape.x+shape.w+1,shape.y+shape.h+2,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(inner,corner,x,y)-1.4f);
    },[](float,float,Rgb) {return Rgb{84,86,92};});
    paintSplitRocker(canvas,inner,corner,4,down(keyIdUp),down(keyIdDown),Rgb{240,241,244},Rgb{176,178,184},Rgb{72,76,88},0.74f);
}

// What's printed on and under each NX70V key, in nx70vKey order, laid out as tg50Legends: the face
// (or two symbols), the blue symbol under the key and the drawn marks. The digits print blue.
const Tg50Legend nx70vLegends[42]={
    {"Q","","1","",Tg50Mark::none},{"W","","2","",Tg50Mark::none},{"E","","3","",Tg50Mark::none},
    {"R","","4","",Tg50Mark::none},{"T","","5","",Tg50Mark::none},{"Y","","6","",Tg50Mark::none},
    {"U","","7","",Tg50Mark::none},{"I","","8","",Tg50Mark::none},{"O","","9","",Tg50Mark::none},
    {"P","","0","",Tg50Mark::none},
    {"A","","~","",Tg50Mark::none},{"S","","!","",Tg50Mark::none},{"D","","%","",Tg50Mark::none},
    {"F","","\"","",Tg50Mark::none},{"G","","'","",Tg50Mark::none},{"H","","(","",Tg50Mark::none},
    {"J","",")","",Tg50Mark::none},{"K","","\\","",Tg50Mark::none},{"L","","_","",Tg50Mark::none},
    {"Tab","","","",Tg50Mark::none},{"Z","","@","",Tg50Mark::none},{"X","","+","",Tg50Mark::none},
    {"C","","*","",Tg50Mark::none},{"V","","#","",Tg50Mark::none},{"B","","$","",Tg50Mark::none},
    {"N","","-","",Tg50Mark::none},{"M","","/","",Tg50Mark::none},{"BS","","Del","",Tg50Mark::none},
    {"Ctrl","","","",Tg50Mark::none},{"Fn","","","",Tg50Mark::none},{"Alt","","","",Tg50Mark::none},
    {"<",",","","",Tg50Mark::none},{">",".","?","",Tg50Mark::none},{":",";","&","",Tg50Mark::none},
    {"","","","",Tg50Mark::up},{"","","=","",Tg50Mark::enter},
    {"Shift","","","",Tg50Mark::none},{"Space","","","",Tg50Mark::none},{"","","","",Tg50Mark::left},
    {"","","","",Tg50Mark::down},{"","","","",Tg50Mark::right},{"Caps","","Num","",Tg50Mark::none},
};

// CLIE PEG-NX70V: pale satin silver. The base from the LCD's foot: a flat grey panel with the round
// app keys and rocker in bright collars, then the keyboard's well of flat round keys. The side
// tab canvas (sidebar) is the lid beside the LCD or the base left of the keyboard. Strip rows map
// to y=top+row*k on either canvas, as for the TG50.
const Rgb nx70vBody{204,206,210};
const Rgb nx70vBlue{70,64,170};

// An NX70V keyboard key: a flat clear cap with a bright rim in a thin grey outline, its legend in
// slanted dark ink (blue on Fn and Alt), amber while held, and the symbols printed under it in blue.
void paintNx70vKey(Canvas& canvas, const SDL_Rect& r, bool held, const Tg50Legend& legend, bool blueFace) {
    const Rgb ink{40,40,46},glow{226,146,44};
    const float R=r.h*0.5f,sink=held ? 0.6f : 0,cx=r.x+r.w*0.5f,cy=r.y+R+sink;
    auto d=[&](float x,float y) {return deviceRoundedDistance(r,R,x,y);};
    // A faint shadow on the deck under the lower edge, then the outline and the rim.
    canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+3,[&](float x,float y) {
        return canvas.edge(d(x-0.3f,y-0.9f)-0.4f)*0.3f;
    },[](float,float,Rgb) {return Rgb{118,120,126};});
    canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+1,[&](float x,float y) {return canvas.edge(d(x,y));},
                 [](float,float,Rgb) {return Rgb{128,130,136};});
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {return canvas.edge(d(x,y)+0.6f);},[&](float,float y,Rgb) {
        const Rgb c=mix(Rgb{232,233,236},Rgb{250,250,252},clamp01((y-r.y)/r.h));
        return held ? c*0.86f : c;
    });
    // The face: a little shaded under the rim's top, lighter towards its foot.
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {return canvas.edge(d(x,y-sink)+1.9f);},[&](float x,float y,Rgb) {
        const float t=clamp01((y-r.y-sink)/r.h);
        Rgb c=mix(Rgb{196,197,201},Rgb{220,221,224},std::sqrt(t));
        c=mix(c*0.9f,c,clamp01(-(d(x,y-sink)+1.9f)/2.5f));
        return held ? c*0.78f : c;
    });
    const Rgb face=held ? glow : blueFace ? nx70vBlue : ink;
    // Italic: the stroke font leans right by slant across a glyph's height.
    const float slant=0.2f;
    auto text=[&](const char* t,float tx,float ty,float size,float weight,Rgb colour) {
        const float hw=tg50TextWidth(t,size)*0.5f+2+2*size,top=ty-2*size,bottom=ty+8*size+1,mid=ty+3*size;
        canvas.paint(tx-hw,top,tx+hw,bottom,[&](float x,float y) {
            return canvas.edge(tg50TextDistance(t,x-tx+slant*(y-mid),y-ty,size)-weight);
        },[&](float,float,Rgb) {return colour;});
    };
    // Thin arrows for the arrow keys and Enter, drawn from segments.
    auto lines=[&](auto distance,Rgb colour) {
        canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {return canvas.edge(distance(x-cx,y-cy)-0.5f);},
                     [&](float,float,Rgb) {return colour;});
    };
    auto arrow=[&](float dx,float dy,float ox,float oy,float len) {
        // Pointing along (dx,dy), centred on (ox,oy), len long, with a small open head.
        return [=](float x,float y) {
            const float tx=ox+dx*len*0.5f,ty=oy+dy*len*0.5f,h=2.2f;
            float e=segment(x,y,ox-dx*len*0.5f,oy-dy*len*0.5f,tx,ty);
            e=std::min(e,segment(x,y,tx,ty,tx-dx*h-dy*h,ty-dy*h+dx*h));
            return std::min(e,segment(x,y,tx,ty,tx-dx*h+dy*h,ty-dy*h-dx*h));
        };
    };
    if(*legend.second) {
        // Two symbols, one over the other.
        text(legend.face,cx-1,cy-8.2f,0.95f,0.45f,face);
        text(legend.second,cx+0.6f,cy+0.6f,0.95f,0.45f,face);
    } else if(*legend.face) {
        const bool word=std::strlen(legend.face)>1;
        const float size=word ? 0.92f : 1.5f;
        text(legend.face,cx,cy-3*size,size,word ? 0.42f : 0.5f,face);
    }
    switch(legend.mark) {
        case Tg50Mark::up: case Tg50Mark::down: {
            // PgUp and PgDn: a short arrow over the word.
            const float dir=legend.mark==Tg50Mark::up ? -1 : 1;
            lines(arrow(0,dir,0,-4.6f,5),face);
            text(dir<0 ? "PgUp" : "PgDn",cx,cy-0.4f,0.62f,0.36f,held ? glow : nx70vBlue);
            break;
        }
        case Tg50Mark::left: case Tg50Mark::right:
            lines(arrow(legend.mark==Tg50Mark::left ? -1 : 1,0,0,0,9),face);
            break;
        case Tg50Mark::enter:
            // Return arrow: down from the right, then left to a head.
            lines([&](float x,float y) {
                float e=std::min(segment(x,y,5,-3.6f,5,1.4f),segment(x,y,5,1.4f,-5.5f,1.4f));
                return std::min(e,std::min(segment(x,y,-5.5f,1.4f,-3.1f,-1),segment(x,y,-5.5f,1.4f,-3.1f,3.8f)));
            },face);
            break;
        default: break;
    }
    // Printed under the key, towards its right; Num sits right of Caps, = under Enter's right end.
    if(*legend.blue) {
        const bool num=std::strcmp(legend.blue,"Num")==0,wide=r.w>r.h+4;
        const float bx=num ? r.x+r.w+7 : wide ? r.x+r.w-5 : cx+7,by=num ? r.y+r.h-6 : r.y+r.h+1.4f;
        text(legend.blue,bx,by,std::strlen(legend.blue)>1 ? 0.72f : 0.9f,0.42f,nx70vBlue);
    }
}

void paintNx70vControls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                        const DeviceControlView& view, const DeviceControlTransform& transform, bool sidebar=false) {
    const float H=view.keyboard ? profile.height : profile.height-profile.keyboardHeight;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float k=sidebar ? transform.scale*profile.unit : 1.f;
    const float top=sidebar ? -transform.sidebarTop*profile.unit : 0.f;
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float ctop=-canvas.originY,cbottom=canvas.h/canvas.s-canvas.originY;
    auto row=[&](float r) {return top+r*k;};
    canvas.paint(left,ctop,right,cbottom,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{26,26,28};});
    auto metal=[&](float x,float y,float shade) {
        const Rgb c=nx70vBody*shade;
        return c+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*4.7f+std::sin(x*0.06f)*1.3f);
    };
    // The base from the LCD's foot to its own, lit from above, with a dark seam where the lid meets it.
    const float b0=row(0),b1=row(H);
    canvas.paint(left,b0,right,b1,[&](float,float y) {
        return canvas.edge(std::max(b0-y,y-b1+0.5f*k));
    },[&](float x,float y,Rgb) {return metal(x,y,1.02f-0.14f*std::pow(clamp01((y-b0)/(b1-b0)),1.3f));});
    canvas.paint(left,b0,right,b0+2.5f*k,[&](float,float y) {return canvas.edge(std::fabs(y-b0-0.7f*k)-0.6f*k)*0.7f;},
                 [](float,float,Rgb) {return Rgb{70,72,78};});
    canvas.paint(left,b1-3*k,right,b1,[&](float,float y) {return canvas.edge(std::fabs(y-b1+1.2f*k)-0.7f*k)*0.6f;},
                 [](float,float,Rgb) {return Rgb{110,112,118};});
    // Rounded lower corners; the left one sits on the side tab's canvas when the tab is on the base.
    {
        const bool tabBeside=(view.sideTab && deviceSideTabBelowScreen(profile,view)) || deviceJogColumnBesideScreen(profile,view);
        const float r=(view.keyboard ? 18.f : 10.f)*k;
        if(sidebar)paintRoundFoot(canvas,left,right,b1,r,Rgb{26,26,28},true,false);
        else paintRoundFoot(canvas,left,right,b1,r,Rgb{26,26,28},!tabBeside,true);
    }
    if(sidebar) {
        paintClieJog(canvas,profile,0,pressed);
        return;
    }

    // The app key panel: flat, a little darker, with a light edge along its foot.
    const SDL_Rect panel{24,16,272,94};
    canvas.paint(panel.x-2,panel.y-2,panel.x+panel.w+2,panel.y+panel.h+3,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(panel,14,x,y-1)-0.6f)-0.5f)*clamp01((y-panel.y-panel.h*0.5f)/20);
    },[](float,float,Rgb) {return Rgb{244,245,248};});
    canvas.paint(panel.x-1,panel.y-1,panel.x+panel.w+1,panel.y+panel.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(panel,14,x,y));
    },[&](float x,float y,Rgb) {return metal(x,y,0.9f-0.04f*clamp01((y-panel.y)/panel.h));});
    const SilverKeyLook keys{Rgb{70,72,78},Rgb{246,247,250},Rgb{184,188,196},Rgb{12,12,14},Rgb{250,250,252},
                             Rgb{70,72,80},Rgb{54,56,62},0.9f,0.7f,0.3f};
    auto collar=[&](const SDL_Rect& r) {
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f,R=r.w*0.5f+3;
        canvas.paint(cx-R-1,cy-R-1,cx+R+1,cy+R+2,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-R);},
                     [&](float,float y,Rgb) {return Rgb{232,234,238}*(0.5f+0.5f*t415Chrome(clamp01((y-cy+R)/(2*R))));});
    };
    const DeviceButton* up=nullptr;const DeviceButton* dn=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key==keyIdUp)up=&b;
        if(b.key==keyIdDown)dn=&b;
        if(b.section!=DeviceControlSection::main || b.key==keyIdUp || b.key==keyIdDown)continue;
        collar(b.bounds);
        paintSilverKey(canvas,b.bounds,b.bounds.w*0.5f,down(b.key),b.icon,0.72f,keys);
    }
    if(up && dn) {
        // The rocker: one round key split across its middle, a triangle on each half; a held half
        // sinks and darkens.
        const SDL_Rect round=up->shape;
        const float cx=round.x+round.w*0.5f,split=float(dn->bounds.y),R=round.w*0.5f;
        collar(round);
        paintSilverKey(canvas,round,R,false,DeviceControlIcon::up,1,keys,false);
        for(int half=0;half<2;++half) {
            const bool held=down(half ? keyIdDown : keyIdUp);
            const float a=half ? split : float(round.y),b=half ? float(round.y+round.h) : split;
            if(held)canvas.paint(round.x,a,round.x+round.w,b,[&](float x,float y) {
                return canvas.edge(std::max(deviceRoundedDistance(round,R,x,y)+0.3f,std::max(a-y,y-b)));
            },[&](float,float,Rgb p) {return p*0.68f;});
            const float ty=half ? split+9.5f : split-9.5f,dir=half ? 1.f : -1.f,sink=held ? 0.7f : 0;
            const std::array<std::array<float,2>,3> t{{{cx-5.5f,ty-dir*2.6f+sink},{cx+5.5f,ty-dir*2.6f+sink},{cx,ty+dir*3.4f+sink}}};
            canvas.paint(cx-7,ty-6,cx+7,ty+7,[&](float x,float y) {return canvas.edge(polygon(x,y,t));},
                         [&](float,float,Rgb) {return held ? Rgb{54,56,62} : Rgb{70,72,80};});
        }
        canvas.paint(round.x,split-1.5f,round.x+round.w,split+1.5f,[&](float x,float y) {
            return canvas.edge(std::fabs(y-split)-0.45f)*canvas.edge(deviceRoundedDistance(round,R,x,y)+1.2f)*0.8f;
        },[](float,float,Rgb) {return Rgb{110,112,120};});
    }

    if(!view.keyboard)return;
    // The keyboard's well: sunk a little into the base, the same grey as the app panel, with a
    // shadow inside its upper edge and a light lip along its foot.
    const SDL_Rect well{5,120,310,200};
    canvas.paint(well.x-2,well.y-2,well.x+well.w+2,well.y+well.h+3,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(well,10,x,y-1)-0.6f)-0.5f)*clamp01((y-well.y-well.h*0.5f)/20);
    },[](float,float,Rgb) {return Rgb{240,241,244};});
    canvas.paint(well.x-1,well.y-1,well.x+well.w+1,well.y+well.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(well,10,x,y));
    },[&](float x,float y,Rgb) {
        const float d=-deviceRoundedDistance(well,10,x,y);
        return metal(x,y,0.93f-0.03f*clamp01((y-well.y)/well.h))*(0.8f+0.2f*clamp01(d/3.5f));
    });
    canvas.paint(well.x-1,well.y-1,well.x+well.w+1,well.y+well.h+1,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(well,10,x,y)+0.4f)-0.45f)*0.75f;
    },[](float,float,Rgb) {return Rgb{104,106,112};});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::keyboard)continue;
        const int index=b.key-keyIdKeyboard;
        if(index<0 || index>=nx70vKeyCount)continue;
        paintNx70vKey(canvas,b.bounds,down(b.key),nx70vLegends[index],index==29 || index==30);
    }
}

// Upstream Group D, PXA boards (GD2).

// Thin-stroke legend text for the GD2 keyboards: tg50 strokes centred on tx with their top at ty,
// leaning right by slant across a glyph's height.
void paintGd2Text(Canvas& canvas, const char* t, float tx, float ty, float size, float weight, Rgb colour,
                  float slant=0) {
    const float hw=tg50TextWidth(t,size)*0.5f+2+2*size,top=ty-2*size,bottom=ty+8*size+1,mid=ty+3*size;
    canvas.paint(tx-hw,top,tx+hw,bottom,[&](float x,float y) {
        return canvas.edge(tg50TextDistance(t,x-tx+slant*(y-mid),y-ty,size)-weight);
    },[&](float,float,Rgb) {return colour;});
}
// Thin marks drawn from segments round (cx,cy): an arrow pointing along (dx,dy) len long, the
// return arrow and Tab's arrow to a bar.
void paintGd2Mark(Canvas& canvas, Tg50Mark mark, float cx, float cy, float scale, Rgb colour, bool tab=false) {
    auto arrow=[&](float x,float y,float dx,float dy,float len) {
        const float tx=dx*len*0.5f,ty=dy*len*0.5f,h=2.2f;
        float e=segment(x,y,-tx,-ty,tx,ty);
        e=std::min(e,segment(x,y,tx,ty,tx-dx*h-dy*h,ty-dy*h+dx*h));
        return std::min(e,segment(x,y,tx,ty,tx-dx*h+dy*h,ty-dy*h-dx*h));
    };
    canvas.paint(cx-8*scale,cy-8*scale,cx+8*scale,cy+8*scale,[&](float px,float py) {
        const float x=(px-cx)/scale,y=(py-cy)/scale;
        float d=1e9f;
        if(tab)d=std::min(arrow(x-1,y,1,0,8),segment(x,y,4.2f,-3,4.2f,3));
        else switch(mark) {
            case Tg50Mark::up: d=arrow(x,y,0,-1,8);break;
            case Tg50Mark::down: d=arrow(x,y,0,1,8);break;
            case Tg50Mark::left: d=arrow(x,y,-1,0,8);break;
            case Tg50Mark::right: d=arrow(x,y,1,0,8);break;
            case Tg50Mark::enter:
                d=std::min(segment(x,y,4,-3.6f,4,1.4f),segment(x,y,4,1.4f,-4.5f,1.4f));
                d=std::min(d,std::min(segment(x,y,-4.5f,1.4f,-2.1f,-1),segment(x,y,-4.5f,1.4f,-2.1f,3.8f)));
                break;
            default: break;
        }
        return canvas.edge(d*scale-0.55f*scale);
    },[&](float,float,Rgb) {return colour;});
}

// Palm Tungsten C: a silver frame down the sides and round the foot, a satin grey face inside it
// holding the keyboard and the app row. What's printed on each thumb key in tungstenCKey order: the
// letter, the blue symbol over its right shoulder and the drawn marks.
struct TungstenCLegend { const char* face; const char* blue; Tg50Mark mark; };
const TungstenCLegend tungstenCLegends[30]={
    {"Q","1",Tg50Mark::none},{"W","2",Tg50Mark::none},{"E","3",Tg50Mark::none},{"R","4",Tg50Mark::none},
    {"T","5",Tg50Mark::none},{"Y","6",Tg50Mark::none},{"U","7",Tg50Mark::none},{"I","8",Tg50Mark::none},
    {"O","9",Tg50Mark::none},{"P","0",Tg50Mark::none},
    {"A",":",Tg50Mark::none},{"S","/",Tg50Mark::none},{"D","+",Tg50Mark::none},{"F","-",Tg50Mark::none},
    {"G","*",Tg50Mark::none},{"H","_",Tg50Mark::none},{"J","\"",Tg50Mark::none},{"K","'",Tg50Mark::none},
    {"L","@",Tg50Mark::none},{"","",Tg50Mark::left},
    {"","",Tg50Mark::right},{"Z","$",Tg50Mark::none},{"X","(",Tg50Mark::none},{"C",")",Tg50Mark::none},
    {"V","#",Tg50Mark::none},{"B","!",Tg50Mark::none},{"N",",",Tg50Mark::none},{"M","?",Tg50Mark::none},
    {".","",Tg50Mark::none},{"","",Tg50Mark::enter},
};
const Rgb tungstenCBody{196,199,204},tungstenCFace{170,173,179},tungstenCBlue{38,104,196};

// An oval thumb key leaning right: a dark outline, a pale cap lit from above, darker and sunk
// while held.
void paintTungstenCThumbKey(Canvas& canvas, const SDL_Rect& r, bool held, const TungstenCLegend& legend) {
    const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f,sink=held ? 0.6f : 0,lean=0.26f;
    const float ca=std::cos(lean),sa=std::sin(lean);
    auto d=[&](float x,float y) {
        const float dx=x-cx,dy=y-cy;
        return palmEllipse(dx*ca+dy*sa,-dx*sa+dy*ca,r.w*0.5f,r.h*0.5f);
    };
    canvas.paint(r.x-3,r.y-3,r.x+r.w+3,r.y+r.h+4,[&](float x,float y) {return clamp01((2-d(x,y-1.4f))/4)*0.35f;},
                 [](float,float,Rgb) {return Rgb{60,62,68};});
    canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+2,[&](float x,float y) {return canvas.edge(d(x,y));},
                 [](float,float,Rgb) {return Rgb{44,46,52};});
    canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+2,[&](float x,float y) {return canvas.edge(d(x,y-sink)+1.1f);},
                 [&](float x,float y,Rgb) {
        const float t=clamp01((y-r.y-sink)/r.h);
        Rgb c=mix(Rgb{246,247,249},Rgb{204,207,213},t);
        c=mix(c*0.84f,c,clamp01(-(d(x,y-sink)+1.1f)/2.4f));
        return held ? c*0.8f : c;
    });
    canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+2,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y-sink)+2)-0.35f)*(held ? 0.1f : 0.6f)*clamp01((cy-y)/(r.h*0.5f));
    },[](float,float,Rgb) {return Rgb{255,255,255};});
    const Rgb ink=held ? Rgb{120,72,30} : Rgb{30,32,38};
    if(*legend.face) {
        const bool dot=legend.face[0]=='.';
        paintGd2Text(canvas,legend.face,cx-(dot ? 0 : 2),cy-(dot ? 4.2f : 3.4f)+sink,dot ? 1.2f : 1.05f,0.62f,ink,0.12f);
    }
    if(*legend.blue)paintGd2Text(canvas,legend.blue,cx+4.6f,r.y+3.2f+sink,0.62f,0.4f,held ? ink : tungstenCBlue);
    if(legend.mark!=Tg50Mark::none)paintGd2Mark(canvas,legend.mark,cx,cy+sink,0.95f,ink,legend.mark==Tg50Mark::right);
}

void paintTungstenCControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const auto chin=smoothChin(W,H,9,46);
    // The frame: lit from above, rolling round at the sides.
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(tungstenCBody*1.05f,tungstenCBody*0.86f,std::pow(clamp01(y/H),1.3f));
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return (c+Rgb{1.5f,1.5f,1.5f}*speckle(x,y))*(1-0.1f*t*t);
    });
    // The face inside the frame, a step down from it with a dark edge and a lit lip outside.
    auto face=[&](float x,float y) {return chin(x,y+9)+9;};
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(std::fabs(face(x,y)-0.9f)-0.6f)*0.7f;},
                 [](float,float,Rgb) {return Rgb{236,238,242};});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(tungstenCFace*1.04f,tungstenCFace*0.9f,clamp01(y/H));
        c=c*(0.9f+0.1f*clamp01(-face(x,y)/3));
        return c+Rgb{1.5f,1.5f,1.5f}*speckle(x*1.3f,y*1.3f);
    });
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(std::fabs(face(x,y)+0.4f)-0.4f)*0.6f;},
                 [](float,float,Rgb) {return Rgb{108,111,118};});
    paintSmoothFoot(canvas,W,0,H,9,46,6,Rgb{238,240,244},0.4f);
    // The top: the screen surround's dark lower edge and a soft shade under it.
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{40,42,48};});
    canvas.paint(0,1,W,6,[&](float,float y) {return 0.15f*clamp01(1-std::fabs(y-2.6f)/2.4f);},
                 [](float,float,Rgb) {return Rgb{20,22,26};});

    const SilverKeyLook keys{Rgb{58,60,66},Rgb{244,245,248},Rgb{194,197,203},Rgb{12,12,13},Rgb{226,228,232},
                             Rgb{46,48,56},Rgb{110,66,28},1.4f,0.76f,0.25f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        const SDL_Rect r=shifted(b.bounds);
        const bool held=down(b.key);
        const int index=b.key-keyIdKeyboard;
        if(b.icon==DeviceControlIcon::legend && index>=0 && index<30) {
            paintTungstenCThumbKey(canvas,r,held,tungstenCLegends[index]);
            continue;
        }
        if(b.icon!=DeviceControlIcon::legend && b.key!=keyIdHome) {
            paintSilverKey(canvas,r,r.w*0.5f,held,b.icon,0.78f,keys);
            continue;
        }
        // The bottom row's pills: Function blue, the rest pale with blue or dark legends.
        const bool fn=index==30;
        SilverKeyLook look=keys;
        if(fn) {look.faceTop=Rgb{70,140,226};look.faceBottom=Rgb{28,86,170};}
        paintSilverKey(canvas,r,deviceButtonCorner(profile,b),held,b.icon,0.6f,look,b.key==keyIdHome);
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f+(held ? 0.7f : 0);
        const Rgb ink=held ? look.inkHeld : look.ink;
        if(index==31) {
            paintGd2Text(canvas,"CAPS",cx-4,cy-2.4f,0.62f,0.42f,ink);
            canvas.paint(cx+5,cy-5,cx+15,cy+5,[&](float x,float y) {
                return canvas.edge(std::min(std::fabs(std::hypot(x-cx-9,y-cy+0.6f)-2.3f),segment(x,y,cx+10.7f,cy+1.1f,cx+13,cy+3.4f))-0.5f);
            },[&](float,float,Rgb) {return held ? ink : tungstenCBlue;});
        } else if(index==32) paintGd2Text(canvas,"SYMBOL",cx,cy-2.4f,0.66f,0.45f,held ? ink : tungstenCBlue);
        else if(index==33) {
            // Command stroke and the menu bar.
            canvas.paint(cx-12,cy-6,cx+12,cy+6,[&](float x,float y) {
                float e=std::min(segment(x,y,cx-9,cy,cx-6.5f,cy+3),segment(x,y,cx-6.5f,cy+3,cx-2,cy-3.6f));
                return canvas.edge(e-0.6f);
            },[&](float,float,Rgb) {return ink;});
            canvas.paint(cx,cy-6,cx+12,cy+6,[&](float x,float y) {
                const float rx=x-cx-6.5f,ry=y-cy;
                return canvas.edge(std::max(std::fabs(rx)-2.4f,std::fabs(ry)-3.2f))*(1-canvas.edge(std::max(std::fabs(rx)-1.2f,std::fabs(ry+0.6f)-1.4f)));
            },[&](float,float,Rgb) {return held ? ink : tungstenCBlue;});
        }
    }
    paintNavigator(canvas,profile,ox,pressed,{Rgb{58,60,66},Rgb{250,251,253},Rgb{168,172,180},Rgb{196,200,206},
                                              Rgb{226,229,234},Rgb{255,255,255},5,0.35f,0.16f,0.72f,
                                              Rgb{70,72,80},Rgb{238,240,244},Rgb{184,188,196},Rgb{255,255,255}});
}

// Palm Tungsten T3: the slider as one moulded silver piece as on the Tungsten T, its lower edge
// bowing into big rounded corners. One dark surround holds the four crescent app keys and the
// wide oval five-way: a convex silver ring round a dished face and a domed pill select key.
const Rgb tungstenT3Body{170,174,180},tungstenT3Under{106,109,115};
void paintTungstenT3Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float W=width,H=profile.height,a=W*0.5f;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto outline=[&](float x,float y,float side,float bottom,float bow,float r) {
        const float u=(x-a)/a,dx=std::fabs(x-a)-(a-side),dy=y-(bottom-bow*u*u);
        const float p=dx+r,q=dy+r;
        return p>0 && q>0 ? std::hypot(p,q)-r : std::max(dx,dy);
    };
    auto body=[&](float x,float y) {return outline(x,y,0,H,12,30);};
    auto face=[&](float x,float y) {return outline(x,y,2.5f,H-11,10,27);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        const float f=face(x,y),t=std::fabs(x-a)/a;
        Rgb c=mix(tungstenT3Body*1.08f,tungstenT3Body*0.9f,std::pow(clamp01(y/(H-12)),1.2f));
        c=(c+Rgb{1.5f,1.5f,1.5f}*speckle(x,y))*(1-0.08f*t*t);
        const Rgb under=mix(tungstenT3Under*1.08f,tungstenT3Under*0.7f,clamp01(1+body(x,y)/12));
        return mix(c,under,clamp01(0.5f+f*canvas.s));
    });
    canvas.paint(0,H*0.5f,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(face(x,y)-0.7f)-0.45f)*0.45f*clamp01((y-H*0.55f)/30);
    },[](float,float,Rgb) {return Rgb{226,229,234};});
    canvas.paint(0,H*0.5f,W,H,[&](float x,float y) {return canvas.edge(std::fabs(body(x,y)+0.6f)-0.5f)*0.6f;},
                 [](float,float,Rgb) {return tungstenT3Under*0.5f;});
    // The top: a fine dark seam, the slider's lit lip and a soft shade under it.
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(y-0.9f);},[](float,float,Rgb) {return Rgb{34,36,40};});
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(std::fabs(y-1.9f)-0.6f)*0.85f;},
                 [](float,float,Rgb) {return Rgb{232,234,238};});
    canvas.paint(0,2,W,8,[&](float,float y) {return 0.12f*clamp01(1-std::fabs(y-3.6f)/2.4f);},
                 [](float,float,Rgb) {return Rgb{20,22,26};});

    SDL_Rect nav=profile.navigator;nav.x+=ox;
    auto dn=[&](float x,float y) {return deviceNavigatorDistance(profile,nav,x,y);};
    std::vector<SDL_Rect> rects;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        rects.push_back(r);
    }
    // A crescent: the key's rounded rectangle less the groove round the oval.
    auto crescent=[&](const SDL_Rect& r,float x,float y) {return std::max(deviceRoundedDistance(r,16,x,y),5.5f-dn(x,y));};
    auto well=[&](float x,float y) {
        float d=dn(x,y)-2.2f;
        for(const auto& r:rects)d=std::min(d,deviceRoundedDistance(r,16,x,y)-2.2f);
        return d;
    };
    const float x0=nav.x-60,x1=nav.x+nav.w+60,y0=nav.y-24,y1=nav.y+nav.h+24;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(well(x,y)-0.7f)-0.6f)*clamp01(0.2f+0.8f*(y-nav.y+16)/(nav.h+32));
    },[](float,float,Rgb) {return Rgb{230,232,236};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(well(x,y));},[&](float,float y,Rgb) {
        return mix(Rgb{48,50,56},Rgb{78,80,86},clamp01((y-nav.y+16)/(nav.h+32)));
    });
    for(size_t i=0,n=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        const SDL_Rect r=rects[n++];
        const bool held=down(b.key),left=r.x+r.w*0.5f<a;
        const float sink=held ? 0.7f : 0;
        auto d=[&](float x,float y) {return crescent(r,x,y-sink);};
        canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+2,[&](float x,float y) {return canvas.edge(d(x,y)+0.3f);},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-r.y-sink)/r.h);
            Rgb c=mix(Rgb{228,230,234},Rgb{164,168,175},t);
            // Lit a little more towards the outer end.
            c=c*(1+0.05f*clamp01(left ? (r.x+r.w*0.4f-x)/(r.w*0.4f) : (x-r.x-r.w*0.6f)/(r.w*0.4f)));
            c=mix(c*0.72f,c,clamp01(-d(x,y)/2.2f));
            return held ? c*(0.74f+0.12f*clamp01(-d(x,y-1.6f)/3)) : c;
        });
        canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+1,[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)+1.1f)-0.35f)*(held ? 0.15f : 0.6f)*clamp01((r.y+r.h*0.5f-y)/(r.h*0.5f));
        },[](float,float,Rgb) {return Rgb{252,253,255};});
        const float ix=left ? r.x+21.f : r.x+r.w-21.f,iy=r.y+r.h*0.5f+(r.y<nav.y ? 3.5f : -3.5f)+sink,s=0.72f;
        canvas.paint(ix-9,iy-9,ix+9,iy+9,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-ix)/s,(y-iy)/s)*s-0.6f*s);
        },[&](float,float,Rgb) {return held ? Rgb{36,38,44} : Rgb{46,48,54};});
    }
    paintNavigator(canvas,profile,ox,pressed,{Rgb{44,46,52},Rgb{250,251,253},Rgb{160,164,172},Rgb{186,190,197},
                                              Rgb{222,225,230},Rgb{255,255,255},9,0.4f,0.22f,0.72f,
                                              Rgb{70,72,80},Rgb{240,242,246},Rgb{176,180,188},Rgb{255,255,255}});
}

// The NX73V, NX80V and NZ90 (nxControls): the base from the hinge down, lit from above, with the Jog
// Dial on the side tab canvas.
struct NxLook {
    Rgb body, seam, foot;
    // Round app and scroll keys.
    SilverKeyLook keys;
    // The keyboard's caps: their hole, face and legends.
    Rgb capTop, capBottom, capEdge, ink, inkHeld, blue, red;
};
// The NX73V's body is a mid grey metal. Photos make it anything from charcoal to a blue silver.
const NxLook nx73vLook{Rgb{138,141,150},Rgb{46,48,55},Rgb{98,101,109},
    {Rgb{38,40,46},Rgb{232,232,228},Rgb{172,172,168},Rgb{14,14,14},Rgb{158,160,168},Rgb{54,54,56},Rgb{120,70,28},1.1f,0.72f,0.3f},
    Rgb{206,210,216},Rgb{230,233,238},Rgb{34,36,42},Rgb{26,26,32},Rgb{150,84,30},Rgb{18,28,116},Rgb{136,8,44}};
const NxLook nx80vLook{Rgb{196,198,203},Rgb{90,92,98},Rgb{112,114,120},
    {Rgb{86,88,94},Rgb{246,247,250},Rgb{186,189,196},Rgb{12,12,14},Rgb{246,247,250},Rgb{54,56,64},Rgb{120,70,28},1.1f,0.72f,0.3f},
    Rgb{218,221,226},Rgb{246,247,250},Rgb{84,87,95},Rgb{34,34,40},Rgb{150,84,30},Rgb{40,56,176},Rgb{184,32,52}};
const NxLook nz90Look{Rgb{68,73,85},Rgb{24,25,30},Rgb{104,109,121},
    {Rgb{58,60,66},Rgb{244,245,248},Rgb{184,187,193},Rgb{12,12,14},Rgb{246,247,250},Rgb{54,58,72},Rgb{120,70,28},1.6f,0.72f,0.3f},
    Rgb{88,94,108},Rgb{58,63,75},Rgb{24,26,32},Rgb{244,245,248},Rgb{240,170,90},Rgb{142,156,250},Rgb{240,104,104}};
const NxLook& nxLook(DeviceControlStyle style) {
    return style==DeviceControlStyle::nz90 ? nz90Look : style==DeviceControlStyle::nx80v ? nx80vLook : nx73vLook;
}

// What the NX73V and NX80V print on and under each key, in nx70vKey order: the face (or its shifted and
// plain symbols), then the characters under it in blue and red. Every one is what both ROMs type.
const Tg50Legend nx80vLegends[42]={
    {"Q","","1","sun",Tg50Mark::none},{"W","","2","\xee",Tg50Mark::none},{"E","","3","\xf4",Tg50Mark::none},
    {"R","","4","\xe9",Tg50Mark::none},{"T","","5","\xeb",Tg50Mark::none},{"Y","","6","\xea",Tg50Mark::none},
    {"U","","7","\xe8",Tg50Mark::none},{"I","","8","\xe2",Tg50Mark::none},{"O","","9","\xe0",Tg50Mark::none},
    {"P","","0","\xe7",Tg50Mark::none},
    {"A","","#","\xec",Tg50Mark::none},{"S","","<","\xf9",Tg50Mark::none},{"D","",">","\xf2",Tg50Mark::none},
    {"F","","(","[",Tg50Mark::none},{"G","",")","]",Tg50Mark::none},{"H","","\\","&",Tg50Mark::none},
    {"J","","$","\"",Tg50Mark::none},{"K","","\x80","'",Tg50Mark::none},{"L","","\xa3","~",Tg50Mark::none},
    {"Tab","","","",Tg50Mark::none},{"Z","","","\xf1",Tg50Mark::none},{"X","","\xb0","\xf6",Tg50Mark::none},
    {"C","","%","\xfc",Tg50Mark::none},{"V","","+","\xe4",Tg50Mark::none},{"B","","/","\xef",Tg50Mark::none},
    {"N","","*","\xdf",Tg50Mark::none},{"M","","=","\xfb",Tg50Mark::none},{"BS","","","Del",Tg50Mark::none},
    {"Ctrl","","","",Tg50Mark::none},{"","","","",Tg50Mark::blueBar},{"","","","",Tg50Mark::redBar},
    {"@","-","-","_",Tg50Mark::none},{":",".",".","?",Tg50Mark::none},{";",",",",","!",Tg50Mark::none},
    {"","","","PgUp",Tg50Mark::up},{"","","","",Tg50Mark::enter},
    {"Shift","","","",Tg50Mark::none},{"Space","","","",Tg50Mark::none},{"","","","",Tg50Mark::left},
    {"","","","PgDn",Tg50Mark::down},{"","","","",Tg50Mark::right},{"CapsLock","","Lock","",Tg50Mark::none},
};

// Legend text on tx with its top at ty, stretched across by wide.
void paintNxText(Canvas& canvas, const char* t, float tx, float ty, float size, float wide, float weight, Rgb colour) {
    const float hw=(tg50TextWidth(t,size)*0.5f+2)*wide+2;
    canvas.paint(tx-hw,ty-2*size,tx+hw,ty+9*size,[&](float x,float y) {
        return canvas.edge(tg50TextDistance(t,(x-tx)/wide,y-ty,size)-weight);
    },[&](float,float,Rgb) {return colour;});
}

// An arrow with a solid head pointing along (dx,dy), len long. The Enter arrow (enter) also turns up at its tail.
void paintNxArrow(Canvas& canvas, float cx, float cy, float dx, float dy, float len, float head, Rgb colour, bool enter=false) {
    const float tx=cx+dx*len*0.5f,ty=cy+dy*len*0.5f,bx=tx-dx*head*1.5f,by=ty-dy*head*1.5f,ex=cx-dx*len*0.5f,ey=cy-dy*len*0.5f;
    const std::array<std::array<float,2>,3> tip{{{tx,ty},{bx-dy*head*0.75f,by+dx*head*0.75f},{bx+dy*head*0.75f,by-dx*head*0.75f}}};
    const float reach=len*0.5f+head+3;
    canvas.paint(cx-reach,cy-reach,cx+reach,cy+reach,[&](float x,float y) {
        float d=segment(x,y,bx,by,ex,ey)-0.55f;
        if(enter)d=std::min(d,segment(x,y,ex,ey,ex,ey-4.5f)-0.55f);
        return canvas.edge(len>head*1.5f ? std::min(d,polygon(x,y,tip)) : polygon(x,y,tip));
    },[&](float,float,Rgb) {return colour;});
}

// An NX73V or NX80V keyboard key: a domed light cap sunk in a round or pill-shaped hole, dark along the
// hole's top and lit along its foot. Red and blue characters under its left and right.
void paintNx80vKey(Canvas& canvas, const SDL_Rect& r, bool held, const Tg50Legend& legend, const NxLook& look) {
    const float R=r.h*0.5f,sink=held ? 0.7f : 0,cx=r.x+r.w*0.5f,cy=r.y+R+sink;
    auto d=[&](float x,float y) {return deviceRoundedDistance(r,R,x,y);};
    canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+3,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)-0.3f)-0.6f)*0.8f*clamp01((y-cy)/R);
    },[&](float,float,Rgb) {return look.keys.lip;});
    canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+1,[&](float x,float y) {return canvas.edge(d(x,y)+0.4f);},[&](float,float y,Rgb) {
        return mix(look.capEdge,look.capEdge+Rgb{36,36,36},clamp01((y-r.y)/r.h));
    });
    auto cap=[&](float x,float y) {return deviceRoundedDistance(r,R,x,y-sink-0.5f)+1.7f;};
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h+1,[&](float x,float y) {return canvas.edge(cap(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(look.capTop,look.capBottom,clamp01((y-r.y-sink)/r.h*1.5f));
        c=mix(c*0.8f,c,clamp01(-cap(x,y)/2.4f));
        return held ? c*0.76f : c;
    });
    const Rgb ink=held ? look.inkHeld : look.ink;
    switch(legend.mark) {
        case Tg50Mark::blueBar: case Tg50Mark::redBar: {
            const Rgb c=legend.mark==Tg50Mark::blueBar ? Rgb{58,104,196} : Rgb{190,52,82};
            canvas.paint(cx-5,cy-5,cx+5,cy+5,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-3.6f);},
                         [&](float,float,Rgb) {return held ? c*0.8f : c;});
            break;
        }
        case Tg50Mark::up:
            paintNxArrow(canvas,cx,cy-4,0,-1,8,3.4f,ink);
            paintNxText(canvas,"PgUp",cx,cy+1.4f,0.86f,0.84f,0.42f,held ? ink : look.red);
            break;
        case Tg50Mark::down:
            paintNxText(canvas,"PgDn",cx,cy-6.4f,0.86f,0.84f,0.42f,held ? ink : look.red);
            paintNxArrow(canvas,cx,cy+4.6f,0,1,8,3.4f,ink);
            break;
        case Tg50Mark::left: paintNxArrow(canvas,cx,cy,-1,0,11,3.6f,ink);break;
        case Tg50Mark::right: paintNxArrow(canvas,cx,cy,1,0,11,3.6f,ink);break;
        case Tg50Mark::enter: paintNxArrow(canvas,cx+7,cy+1,-1,0,20,4,ink,true);break;
        case Tg50Mark::none: break;
    }
    if(*legend.second) {
        paintNxText(canvas,legend.face,cx,cy-9,1.2f,0.95f,0.55f,ink);
        paintNxText(canvas,legend.second,cx,cy-(*legend.second=='-' ? -2.f : 0.6f),1.2f,0.95f,0.6f,ink);
    } else if(std::strcmp(legend.face,"CapsLock")==0) {
        paintNxText(canvas,"Caps",cx-10.4f,cy-4.2f,1.4f,0.72f,0.58f,ink);
        paintNxText(canvas,"Lock",cx+11.4f,cy-4.2f,1.4f,0.72f,0.58f,ink);
    } else if(*legend.face) {
        const bool word=std::strlen(legend.face)>1;
        const float size=word ? 1.4f : 2.f;
        paintNxText(canvas,legend.face,cx,cy-3*size,size,word ? (r.w>r.h ? 0.86f : 0.76f) : 0.9f,word ? 0.58f : 0.72f,ink);
    }
    // Under the key, on the body. A wide key has only one, at its end.
    const float under=r.y+r.h+2.4f;
    const bool wide=r.w>r.h;
    if(*legend.blue)paintNxText(canvas,legend.blue,wide ? r.x+r.w-8 : cx+7.2f,under,1,0.92f,0.5f,look.blue);
    if(std::strcmp(legend.red,"sun")==0) {
        const float sx=cx-7.2f,sy=under+3;
        canvas.paint(sx-5,sy-5,sx+5,sy+5,[&](float x,float y) {
            float e=std::fabs(std::hypot(x-sx,y-sy)-1.6f)-0.4f;
            for(int i=0;i<8;++i) {
                const float a=degrees(i*45.f),u=std::cos(a),v=std::sin(a);
                e=std::min(e,segment(x,y,sx+u*2.9f,sy+v*2.9f,sx+u*3.8f,sy+v*3.8f)-0.4f);
            }
            return canvas.edge(e);
        },[&](float,float,Rgb) {return look.red;});
    } else if(*legend.red && std::strncmp(legend.red,"Pg",2)!=0)
        paintNxText(canvas,legend.red,wide ? r.x+8 : cx-7.2f,under,1,0.92f,0.5f,look.red);
}

// What the NZ90 types with Alt, printed in red under the left of a key, in nx70vKey order from Q to B.
const char* const nz90Red[25]={"\xb0","\xe9","\x80","\xdf","\xeb","\xea","\xe8","\xc7","\xe7","\xe0",
                               "","","\xdc","\xfc","\xef","","","","",
                               "","\xd6","\xf6","\xc4","\xe4","\xa3"};

// An NZ90 keyboard key: a rounded square cap in the body's colour, its wide white legend on it and the
// Fn characters under it in blue, Alt's in red. legend is the
// NX70V's, but the NZ90 types _ on L and - on N.
void paintNz90Key(Canvas& canvas, const SDL_Rect& r, float corner, bool held, const Tg50Legend& legend, int index,
                  const NxLook& look) {
    const float sink=held ? 0.6f : 0,cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f+sink;
    auto d=[&](float x,float y) {return deviceRoundedDistance(r,corner,x,y);};
    canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+3,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)-0.5f)-0.5f)*0.5f*clamp01((y-cy)/(r.h*0.5f));
    },[&](float,float,Rgb) {return look.foot;});
    canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+1,[&](float x,float y) {return canvas.edge(d(x,y));},
                 [&](float,float,Rgb) {return look.capEdge;});
    auto cap=[&](float x,float y) {return d(x,y-sink)+1.4f;};
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {return canvas.edge(cap(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(look.capTop,look.capBottom,clamp01((y-r.y-sink)/r.h));
        c=mix(c*0.84f,c,clamp01(-cap(x,y)/2));
        return held ? c*0.72f : c;
    });
    canvas.paint(r.x,r.y,r.x+r.w,cy,[&](float x,float y) {
        return canvas.edge(std::fabs(cap(x,y)+0.8f)-0.35f)*(held ? 0.1f : 0.5f)*clamp01((cy-y)/(r.h*0.5f));
    },[](float,float,Rgb) {return Rgb{146,152,168};});
    const Rgb ink=held ? look.inkHeld : index==29 ? look.blue : index==30 ? look.red : look.ink;
    switch(legend.mark) {
        case Tg50Mark::up: paintNxArrow(canvas,cx,cy,0,-1,6,6,ink);break;
        case Tg50Mark::down: paintNxArrow(canvas,cx,cy,0,1,6,6,ink);break;
        case Tg50Mark::left: paintNxArrow(canvas,cx,cy,-1,0,6,6,ink);break;
        case Tg50Mark::right: paintNxArrow(canvas,cx,cy,1,0,6,6,ink);break;
        case Tg50Mark::enter: paintNxArrow(canvas,cx+14,cy+3,-1,0,18,5,ink,true);break;
        default: break;
    }
    if(*legend.second) {
        paintNxText(canvas,legend.face,cx-4,cy-9,1.25f,1.05f,0.75f,ink);
        paintNxText(canvas,legend.second,cx+4.6f,cy-1.4f,1.25f,1.05f,0.75f,ink);
    } else if(*legend.face) {
        const bool word=std::strlen(legend.face)>1;
        const float size=word ? (r.w>r.h ? 1.25f : 1.1f) : 1.75f;
        paintNxText(canvas,legend.face,cx,cy-3*size,size,word ? 1.05f : 1.55f,word ? 0.6f : 0.95f,ink);
    }
    const char* blue=legend.mark==Tg50Mark::up ? "PgUp" : legend.mark==Tg50Mark::down ? "PgDn" :
                       index==18 ? "_" : index==25 ? "-" : legend.blue;
    if(*blue) {
        const bool word=std::strlen(blue)>1;
        const float bx=legend.mark==Tg50Mark::up || legend.mark==Tg50Mark::down ? cx : r.x+r.w-(word ? 8.f : 3.f);
        paintNxText(canvas,blue,bx,r.y+r.h+1.6f,0.96f,1.05f,0.5f,look.blue);
    }
    if(index<25 && *nz90Red[index])paintNxText(canvas,nz90Red[index],r.x+4,r.y+r.h+1.6f,0.96f,1.05f,0.5f,look.red);
}

void paintNxControls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                     const DeviceControlView& view, const DeviceControlTransform& transform, bool sidebar=false) {
    const NxLook& look=nxLook(profile.style);
    const bool nz90=profile.style==DeviceControlStyle::nz90;
    const float H=view.keyboard ? profile.height : profile.height-profile.keyboardHeight;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float k=sidebar ? transform.scale*profile.unit : 1.f;
    const float top=sidebar ? -transform.sidebarTop*profile.unit : 0.f;
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float ctop=-canvas.originY,cbottom=canvas.h/canvas.s-canvas.originY;
    auto row=[&](float r) {return top+r*k;};
    canvas.paint(left,ctop,right,cbottom,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{26,26,28};});
    auto metal=[&](float x,float y,float shade) {
        const Rgb c=look.body*shade;
        return c+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*4.7f+std::sin(x*0.06f)*1.3f);
    };
    const float b0=row(0),b1=row(H);
    canvas.paint(left,b0,right,b1,[&](float,float y) {return canvas.edge(std::max(b0-y,y-b1+0.5f*k));},
                 [&](float x,float y,Rgb) {return metal(x,y,1.02f-0.14f*std::pow(clamp01((y-b0)/(b1-b0)),1.3f));});
    canvas.paint(left,b0,right,b0+2.5f*k,[&](float,float y) {return canvas.edge(std::fabs(y-b0-0.7f*k)-0.6f*k)*0.7f;},
                 [&](float,float,Rgb) {return look.seam;});
    canvas.paint(left,b1-3*k,right,b1,[&](float,float y) {return canvas.edge(std::fabs(y-b1+1.2f*k)-0.7f*k)*0.6f;},
                 [&](float,float,Rgb) {return look.foot;});
    {
        const bool tabBeside=(view.sideTab && deviceSideTabBelowScreen(profile,view)) || deviceJogColumnBesideScreen(profile,view);
        const float r=(view.keyboard ? 18.f : 10.f)*k;
        if(sidebar)paintRoundFoot(canvas,left,right,b1,r,Rgb{26,26,28},true,false);
        else paintRoundFoot(canvas,left,right,b1,r,Rgb{26,26,28},!tabBeside,true);
    }
    if(sidebar) {
        paintClieJog(canvas,profile,0,pressed);
        return;
    }

    if(nz90) {
        // The silver plate hanging from the hinge, its foot bulging round the lower scroll key.
        const SDL_Rect plate{38,-24,244,90};
        const SDL_Rect low=[&] {
            for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==keyIdDown)return profile.buttons[i].bounds;
            return SDL_Rect{};
        }();
        auto d=[&](float x,float y) {
            const float a=deviceRoundedDistance(plate,14,x,y),b=std::hypot(x-low.x-low.w*0.5f,y-low.y-low.h*0.5f)-(low.w*0.5f+9);
            // A smooth join, 8 units round the neck.
            const float m=clamp01(0.5f+0.5f*(b-a)/8);
            return b+(a-b)*m-8*m*(1-m);
        };
        canvas.paint(plate.x-4,0,plate.x+plate.w+4,82,[&](float x,float y) {return clamp01((2.5f-d(x,y-1.8f))/5)*0.55f;},
                     [](float,float,Rgb) {return Rgb{12,13,18};});
        canvas.paint(plate.x-2,0,plate.x+plate.w+2,80,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
            const Rgb c=mix(Rgb{214,216,221},Rgb{190,193,199},clamp01(y/70));
            return mix(c*0.86f,c,clamp01(-d(x,y)/1.8f))+Rgb{3,3,3}*speckle(x*0.05f,y*1.5f);
        });
        canvas.paint(left,0,right,2.5f,[&](float,float y) {return canvas.edge(std::fabs(y-0.7f)-0.6f)*0.7f;},
                     [&](float,float,Rgb) {return look.seam;});
    }
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main)continue;
        const SDL_Rect& r=b.bounds;
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f;
        const bool held=down(b.key),scroll=b.key==keyIdUp || b.key==keyIdDown;
        if(!nz90 && !scroll) {
            // The wide shallow ring round an app key, dark above and lit below.
            canvas.paint(cx-26,cy-26,cx+26,cy+26,[&](float x,float y) {
                return canvas.edge(std::fabs(std::hypot(x-cx,y-cy)-23)-0.7f)*0.75f;
            },[&](float x,float y,Rgb) {
                return mix(look.keys.groove,look.keys.lip,clamp01(0.5f+((y-cy)*0.8f+(x-cx)*0.4f)/16));
            });
        }
        paintSilverKey(canvas,r,r.w*0.5f,held,b.icon,nz90 ? 0.86f : 0.68f,look.keys,!scroll);
        if(scroll) {
            const float dir=b.key==keyIdUp ? -1.f : 1.f,sink=held ? 0.7f : 0;
            paintNxArrow(canvas,cx,cy+sink,0,dir,4.6f,4.6f,held ? look.keys.inkHeld : look.keys.ink);
        }
    }
    if(!view.keyboard)return;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::keyboard)continue;
        const int index=b.key-keyIdKeyboard;
        if(index<0 || index>=nx70vKeyCount)continue;
        if(nz90)paintNz90Key(canvas,b.bounds,b.corner,down(b.key),nx70vLegends[index],index,look);
        else paintNx80vKey(canvas,b.bounds,down(b.key),nx80vLegends[index],look);
    }
}

// Windows Mobile iPAQs. The body fills the strip, darker at its edge, and its lower corners
// round off into the window background.
const Rgb ipaqBackground{18,19,22};
// The shade runs from top to bottom over span units, the body's height unless given.
// A round LED: green, red or amber (SoC::Attention colour bits) with a soft glow, dark grey when off. size
// scales it for strips with more units per pixel.
void paintLedLamp(Canvas& canvas, float lx, float ly, uint8_t colour, float size) {
    const bool green=colour&1,red=colour&2;
    const Rgb lamp=colour == 4 ? Rgb{70,150,255} : green && red ? Rgb{255,170,40} :
                   green ? Rgb{80,232,110} : red ? Rgb{255,72,60} : Rgb{34,35,39};
    const float k=size;
    if(colour) canvas.paint(lx-8*k,ly-8*k,lx+8*k,ly+8*k,[&](float x,float y) {
        return clamp01(1-std::hypot(x-lx,y-ly)/(7*k))*0.4f;
    },[&](float,float,Rgb) {return lamp;});
    canvas.paint(lx-5*k,ly-5*k,lx+5*k,ly+5*k,[&](float x,float y) {return canvas.edge(std::hypot(x-lx,y-ly)-3.6f*k);},
                 [](float,float,Rgb) {return Rgb{12,12,14};});
    canvas.paint(lx-5*k,ly-5*k,lx+5*k,ly+5*k,[&](float x,float y) {return canvas.edge(std::hypot(x-lx,y-ly)-2.8f*k);},
                 [&](float x,float y,Rgb) {
        // A small highlight up and to the left.
        const float g=clamp01(1-std::hypot(x-lx+0.9f*k,y-ly+0.9f*k)/(1.6f*k));
        return lamp+Rgb{60,60,60}*(g*g);
    });
}

void paintIpaqBody(Canvas& canvas, float width, float H, float corner, Rgb top, Rgb bottom, float grain, float span=0) {
    if(span<=0)span=H;
    const SDL_Rect body{0,-int(corner)-2,int(width),int(H+corner)+2};
    canvas.paint(0,0,width,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    auto d=[&](float x,float y) {return deviceRoundedDistance(body,corner,x,y);};
    canvas.paint(0,0,width,H,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(top,bottom,std::pow(clamp01(y/span),1.2f))+Rgb{grain,grain,grain}*speckle(x,y);
        const float t=std::fabs(x-width*0.5f)/(width*0.5f);
        // The body curves away towards its outline.
        return c*(1-0.12f*t*t)*(1-0.3f*clamp01(1+d(x,y)/5));
    });
}

// A round dark key in a raised metal ring, hit by its whole ring: the ring lit from above, a
// dark groove, a glossy dome with a soft highlight and a light icon. Held keys sink and darken.
// chrome draws a mirror chrome dome with a dark icon instead.
void paintIpaqRoundKey(Canvas& canvas, const SDL_Rect& hit, bool held, DeviceControlIcon icon, float iconScale,
                       bool chrome=false) {
    const float cx=hit.x+hit.w*0.5f,cy=hit.y+hit.h*0.5f,R=hit.w*0.5f,dome=R*0.78f,sink=held ? 0.8f : 0;
    const float x0=hit.x-4,y0=hit.y-4,x1=hit.x+hit.w+4,y1=hit.y+hit.h+5;
    auto dr=[&](float x,float y) {return std::hypot(x-cx,y-cy)-R;};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2-dr(x,y-1.6f))/4)*0.35f;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dr(x,y));},[&](float x,float y,Rgb) {
        // Bright metal falling off to the lower half, with a lit lip at the very bottom.
        const float t=clamp01((y-hit.y)/hit.h);
        Rgb c=mix(Rgb{248,249,252},Rgb{128,132,140},std::pow(t,0.8f));
        return mix(c,Rgb{214,218,226},clamp01((t-0.86f)*7)*clamp01(1+dr(x,y)/1.5f));
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-dome-1.4f);},
                 [](float,float,Rgb) {return Rgb{22,23,27};});
    auto dk=[&](float x,float y) {return std::hypot(x-cx,y-cy-sink)-dome;};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dk(x,y));},[&](float x,float y,Rgb) {
        const float r=std::hypot((x-cx+dome*0.15f)/dome,(y-cy-sink+dome*0.35f)/(dome*0.8f));
        Rgb c=Rgb{38,40,46}+Rgb{40,42,48}*std::pow(clamp01(1-r),1.6f);
        if(chrome) {
            // Bright above, a dark reflected band just below the middle, lit again at the bottom.
            const float t=(y-cy-sink)/dome;
            c=mix(Rgb{238,241,246},Rgb{150,156,166},clamp01((t+0.8f)/1.1f));
            c=mix(c,Rgb{92,98,110},std::exp(-std::pow((t-0.35f)/0.22f,2.f)));
            c=mix(c,Rgb{206,211,220},clamp01((t-0.6f)*3));
        }
        c=mix(Rgb{16,17,20},c,clamp01(-dk(x,y)/3));
        return held ? c*(0.5f+0.15f*clamp01(-dk(x,y-1.6f)/3)) : c;
    });
    // A fine highlight round the top of the dome.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dk(x,y)+1)-0.4f)*(held ? 0.1f : 0.5f)*clamp01((cy-y)/dome);
    },[](float,float,Rgb) {return Rgb{128,132,142};});
    const Rgb ink=chrome ? (held ? Rgb{50,52,58} : Rgb{20,22,26}) : held ? Rgb{96,99,106} : Rgb{206,209,216};
    const float k=iconScale,reach=11*k,icy=cy+sink;
    canvas.paint(cx-reach,icy-reach,cx+reach,icy+reach,[&](float x,float y) {
        return canvas.edge(iconDistance(icon,(x-cx)/k,(y-icy)/k)*k-0.6f*k);
    },[&](float,float,Rgb) {return ink;});
}

// rx1950 five-way: a near-square mirror chrome pad in a thin silver ring, four small ticks and a
// dark glossy centre key.
void paintIpaqChromeNavigator(Canvas& canvas, const DeviceControlProfile& profile, int ox, DeviceKeyMask pressed) {
    SDL_Rect n=profile.navigator,sel=profile.select;n.x+=ox;sel.x+=ox;
    const float corner=profile.navigatorCorner,ring=4,cx=n.x+n.w*0.5f,cy=n.y+n.h*0.5f;
    const SDL_Rect pad{n.x+int(ring),n.y+int(ring),n.w-2*int(ring),n.h-2*int(ring)};
    auto dn=[&](float x,float y) {return deviceRoundedDistance(n,corner,x,y);};
    auto dp=[&](float x,float y) {return deviceRoundedDistance(pad,corner-ring,x,y);};
    const float x0=n.x-4,y0=n.y-3,x1=n.x+n.w+4,y1=n.y+n.h+6;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2.5f-dn(x,y-2))/5)*0.5f;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    // A thin satin silver ring with a dark seam inside it.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dn(x,y));},[&](float,float y,Rgb) {
        return mix(Rgb{236,238,242},Rgb{150,154,162},clamp01((y-n.y)/n.h));
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y)-1);},[](float,float,Rgb) {return Rgb{40,42,48};});
    // Mirror chrome: a bright band along the top, dark reflections across the middle and a lit
    // lower lip, a little darker towards the sides, dished towards the centre key.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-pad.y)/pad.h),side=std::fabs(x-cx)/(pad.w*0.5f);
        Rgb c=t<0.22f ? mix(Rgb{240,242,246},Rgb{74,77,86},t/0.22f)
            : t<0.55f ? mix(Rgb{74,77,86},Rgb{128,132,142},(t-0.22f)/0.33f)
            : t<0.85f ? mix(Rgb{128,132,142},Rgb{64,66,74},(t-0.55f)/0.3f)
                      : mix(Rgb{64,66,74},Rgb{214,217,224},(t-0.85f)/0.15f);
        c=c*(1-0.25f*side*side);
        // A bright rolled edge just inside the seam.
        c=mix(c,Rgb{248,249,252},canvas.edge(std::fabs(dp(x,y)+1.5f)-0.6f)*0.6f*(t<0.5f ? 1.f : 0.5f));
        return c*(1-0.5f*navigatorHeld(n,x,y,pressed));
    });
    // Small tick marks halfway out from the centre key, one per direction.
    const float ax=(sel.w*0.5f+pad.w*0.5f)*0.5f+2,ay=(sel.h*0.5f+pad.h*0.5f)*0.5f+2;
    for(auto [dx,dy]:{std::pair<float,float>{0,-1},{0,1},{-1,0},{1,0}}) {
        const float tx=cx+dx*ax,ty=cy+dy*ay;
        canvas.paint(tx-6,ty-6,tx+6,ty+6,[&](float x,float y) {
            return canvas.edge(segment(x,y,tx-dx*3.5f,ty-dy*3.5f,tx+dx*3.5f,ty+dy*3.5f)-0.7f)*0.85f;
        },[](float,float,Rgb) {return Rgb{30,31,36};});
    }
    // The centre key: dark glossy, in a bright groove, with a soft highlight high on its face.
    const bool held=(pressed&deviceKeyBit(keyIdSelect))!=0;
    const float sc=profile.selectCorner,sink=held ? 1.f : 0;
    auto ds=[&](float x,float y) {return deviceRoundedDistance(sel,sc,x,y);};
    canvas.paint(sel.x-4,sel.y-4,sel.x+sel.w+4,sel.y+sel.h+5,[&](float x,float y) {return canvas.edge(ds(x,y)-2.2f);},
                 [&](float,float y,Rgb) {return mix(Rgb{236,238,242},Rgb{120,124,132},clamp01((y-sel.y)/sel.h));});
    canvas.paint(sel.x-4,sel.y-4,sel.x+sel.w+4,sel.y+sel.h+5,[&](float x,float y) {return canvas.edge(ds(x,y-sink));},
                 [&](float x,float y,Rgb) {
        const float t=clamp01((y-sel.y-sink)/sel.h);
        Rgb c=mix(Rgb{28,29,34},Rgb{70,73,80},t);
        const float r=std::hypot((x-sel.x-sel.w*0.5f)/(sel.w*0.34f),(y-sel.y-sink-sel.h*0.28f)/(sel.h*0.16f));
        c=mix(c,Rgb{236,238,244},clamp01(1-r)*0.8f);
        return held ? c*0.45f : c;
    });
}

// iPAQ rx1950: satin silver, round dark keys in bright rings close round a chrome five-way, over
// the big rounded U chin measured from the photo: the face's sides run 55 units past the screen's
// and curve in with a 168-unit radius to the bottom at 196, the dark underside showing below it.
// The charge LED sits in the thin band at the top right, by the Wireless key.
void paintRx1950Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                         DeviceStick stick) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float bottom=196,radius=168,reach=55;
    const SDL_Rect face{int(ox-reach),-int(radius)-2,int(profile.width+2*reach),int(bottom+radius)+2};
    const SDL_Rect under{face.x+8,face.y+13,face.w-16,face.h};
    auto df=[&](float x,float y) {return deviceRoundedDistance(face,radius,x,y);};
    auto du=[&](float x,float y) {return deviceRoundedDistance(under,radius-8,x,y);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    // The dark underside, lit faintly along its lower edge.
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(du(x,y));},[&](float x,float y,Rgb) {
        const Rgb c=Rgb{30,31,36}+Rgb{2,2,2}*speckle(x,y);
        return mix(c,Rgb{70,72,80},canvas.edge(std::fabs(du(x,y)+1.6f)-0.7f)*0.6f);
    });
    // The silver face: lighter high up, darker towards the chin's outline, with a bright rolled
    // edge round the curve.
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(df(x,y));},[&](float x,float y,Rgb) {
        const float d=df(x,y),t=std::fabs(x-W*0.5f)/(W*0.5f+reach);
        Rgb c=mix(Rgb{212,215,221},Rgb{168,172,180},std::pow(clamp01(y/bottom),1.3f))+Rgb{6,6,6}*speckle(x,y);
        // A soft sheen across the chin under the keys.
        c=c+Rgb{14,14,16}*std::exp(-std::pow((y-bottom*0.78f)/18,2.f))*(1-t);
        c=c*(1-0.1f*t*t)*(1-0.32f*clamp01(1+d/9));
        return mix(c,Rgb{236,238,243},canvas.edge(std::fabs(d+2.2f)-0.8f)*0.55f*clamp01((y-60)/60));
    });
    // The lower edge of the screen's bezel.
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(y-1.6f);},[](float,float,Rgb) {return Rgb{70,73,80};});
    canvas.paint(0,0,W,8,[&](float,float y) {return canvas.edge(std::fabs(y-3.2f)-1.2f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{244,246,250};});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        paintIpaqRoundKey(canvas,r,down(b.key),b.icon,1.3f);
    }
    paintIpaqChromeNavigator(canvas,profile,ox,pressed);
    if(stick.lampShown) paintLedLamp(canvas,float(ox+458),10,stick.lamp,1.4f);
}

// Compaq iPAQ H3600 and H3700: one silver body colour, a little lighter high up, rolling away
// darker towards its outline, which runs to elliptical lower corners past the strip's sides.
// The H3700 has dark keys in chrome rings and its joypad's upper and lower lobes pulled in.
struct IpaqH3600Look { Rgb top, bottom; float chinBottom; bool darkKeys; float lobeY; };
const IpaqH3600Look ipaqH3600Look{Rgb{206,209,214},Rgb{172,175,181},float(ipaqH3600ChinBottom),false,66};
const IpaqH3600Look ipaqH3700Look{Rgb{206,209,214},Rgb{172,175,181},float(ipaqH3700ChinBottom),true,40};

// Distance to a body whose sides run straight down at L and R to elliptical lower corners rx
// across and ry high, with its lowest row at B; negative inside.
float roundedChinDistance(float x, float y, float L, float R, float B, float rx, float ry) {
    const float cx=x<L+rx ? L+rx : x>R-rx ? R-rx : x,cy=B-ry;
    if(y<=cy || cx==x)return box(x,y,L,-400,R,B);
    const float dx=x-cx,dy=y-cy,e=ellipse(dx,dy,rx,ry);
    return dx*dx/(rx*rx)+dy*dy/(ry*ry)>1 ? e : -e;
}

// The body filled to its chin, its colour running from top to bottom, darker near the outline
// with a fine lit line where the edge turns under.
void paintChinBody(Canvas& canvas, float W, float H, float L, float R, float B, float rx, float ry, Rgb top,
                   Rgb bottom, float grain) {
    auto d=[&](float x,float y) {return roundedChinDistance(x,y,L,R,B,rx,ry);};
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(top,bottom,std::pow(clamp01(y/B),1.2f))+Rgb{grain,grain,grain}*speckle(x,y);
        c=c*(1-0.35f*std::pow(clamp01(1+d(x,y)/14),2.f));
        return mix(c,top*1.05f,canvas.edge(std::fabs(d(x,y)+2.5f)-0.6f)*0.4f*clamp01((y-B*0.4f)/(B*0.3f)));
    });
}

void paintIpaqH3600Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                            const IpaqH3600Look& look) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    paintChinBody(canvas,W,H,ox-60.f,ox+profile.width+60.f,look.chinBottom,210,150,look.top,look.bottom,3);
    // The LCD's lower edge.
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.5f)*0.85f;},[](float,float,Rgb) {return Rgb{40,42,48};});
    // Round keys: a soft dark well, then a silver dome in a bright ring.
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f,R=r.w*0.5f;
        canvas.paint(cx-R-8,cy-R-8,cx+R+8,cy+R+9,[&](float x,float y) {
            return clamp01((3-(std::hypot(x-cx,y-cy-1)-R-3))/5)*0.55f;
        },[&](float,float,Rgb) {return look.bottom*0.35f;});
        paintIpaqRoundKey(canvas,r,down(b.key),b.icon,look.darkKeys ? 1.1f : 1.35f,!look.darkKeys);
    }
    // The joypad's chrome surround: a disc with four lobes, blended smoothly.
    const SDL_Rect n{profile.navigator.x+ox,profile.navigator.y,profile.navigator.w,profile.navigator.h};
    const float cx=n.x+n.w*0.5f,cy=n.y+n.h*0.5f;
    auto smin=[](float a,float b,float k) {const float h=clamp01(0.5f+0.5f*(b-a)/k);return b+(a-b)*h-k*h*(1-h);};
    auto flower=[&](float x,float y) {
        const float u=x-cx,v=y-cy;
        float d=std::hypot(u,v)-92;
        for(auto [ax,ay]:{std::pair<float,float>{66,0},{-66,0},{0,look.lobeY},{0,-look.lobeY}})d=smin(d,std::hypot(u-ax,v-ay)-46,18);
        return d;
    };
    const float x0=n.x-10,y0=n.y-10,x1=n.x+n.w+10,y1=n.y+n.h+12;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((3-flower(x,y-2.5f))/6)*0.5f;},
                 [](float,float,Rgb) {return Rgb{20,21,24};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(flower(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-n.y)/n.h);
        Rgb c=t<0.2f ? mix(Rgb{246,247,250},Rgb{120,124,134},t/0.2f)
            : t<0.6f ? mix(Rgb{120,124,134},Rgb{176,180,188},(t-0.2f)/0.4f)
            : t<0.86f ? mix(Rgb{176,180,188},Rgb{70,72,80},(t-0.6f)/0.26f)
                      : mix(Rgb{70,72,80},Rgb{226,229,235},(t-0.86f)/0.14f);
        c=mix(c,Rgb{250,251,253},canvas.edge(std::fabs(flower(x,y)+1.6f)-0.5f)*0.6f);
        return c*(1-0.35f*navigatorHeld(n,x,y,pressed));
    });
    // The pad: a pale disc in a dark seam, dished a little, with eight dark slots.
    const float pr=82;
    canvas.paint(cx-pr-4,cy-pr-4,cx+pr+4,cy+pr+4,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-pr-2);},
                 [](float,float,Rgb) {return Rgb{38,40,46};});
    canvas.paint(cx-pr,cy-pr,cx+pr,cy+pr,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-pr);},
                 [&](float x,float y,Rgb) {
        const float r=std::hypot(x-cx,y-cy)/pr,t=clamp01((y-cy+pr)/(2*pr));
        Rgb c=mix(Rgb{214,220,226},Rgb{178,184,192},t)*(1-0.06f*std::exp(-std::pow((r-0.6f)/0.25f,2.f)));
        c=mix(c*0.75f,c,clamp01((pr-std::hypot(x-cx,y-cy))/4));
        const float held=navigatorHeld(n,x,y,pressed);
        const bool centre=(pressed&deviceKeyBit(keyIdSelect))!=0 && r<0.25f;
        return c*(1-0.3f*held)*(centre ? 0.7f : 1.f);
    });
    for(int k=0;k<8;++k) {
        const float a=k*0.785398f,dx=std::cos(a),dy=std::sin(a),r0=k%4==0 ? 28.f : 30.f,r1=k%4==0 ? 72.f : 66.f;
        canvas.paint(cx-pr,cy-pr,cx+pr,cy+pr,[&](float x,float y) {
            return canvas.edge(segment(x,y,cx+dx*r0,cy+dy*r0,cx+dx*r1,cy+dy*r1)-2.6f);
        },[&](float x,float y,Rgb) {return Rgb{44,46,52}*(1-0.3f*navigatorHeld(n,x,y,pressed));});
    }
}

// Compaq iPAQ H3800: the silver face to a shallow chin, the dark underside under it, small chrome
// keys and the wide oval joypad in a chrome rim.
void paintA300Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float height = profile.height;
    const int offset = (width - profile.width) / 2;
    canvas.paint(0, 0, width, height, [](float, float) { return 1.f; },
                 [height](float, float y, Rgb) {
                     return mix(Rgb{225, 226, 229}, Rgb{182, 187, 195}, clamp01(y / height));
                 });
    for (size_t i = 0; i < profile.count; ++i) {
        const auto& button = profile.buttons[i];
        SDL_Rect rect = button.bounds;
        rect.x += offset;
        paintIpaqRoundKey(canvas, rect, (pressed & deviceKeyBit(button.key)) != 0, button.icon, 0.8f, true);
    }
}

void paintIpaqH3800Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float L=ox-14.f,R=ox+profile.width+14.f,B=ipaqH3800FaceBottom;
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    // The dark underside showing under the chin.
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(roundedChinDistance(x,y,L+6,R-6,B+10,224,120));},
                 [&](float x,float y,Rgb) {return Rgb{36,37,42}+Rgb{2,2,2}*speckle(x,y);});
    paintChinBody(canvas,W,H,L,R,B,230,120,Rgb{220,222,227},Rgb{186,189,195},2.5f);
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.5f)*0.85f;},[](float,float,Rgb) {return Rgb{44,46,52};});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        paintIpaqRoundKey(canvas,r,down(b.key),b.icon,1.05f,true);
    }
    const SDL_Rect n{profile.navigator.x+ox,profile.navigator.y,profile.navigator.w,profile.navigator.h};
    const float cx=n.x+n.w*0.5f,cy=n.y+n.h*0.5f,rx=n.w*0.5f,ry=n.h*0.5f;
    auto oval=[&](float x,float y,float ax,float ay) {
        const float e=ellipse(x-cx,y-cy,ax,ay);
        return (x-cx)*(x-cx)/(ax*ax)+(y-cy)*(y-cy)/(ay*ay)>1 ? e : -e;
    };
    const float x0=n.x-8,y0=n.y-8,x1=n.x+n.w+8,y1=n.y+n.h+10;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((3-oval(x,y-2.5f,rx,ry))/6)*0.45f;},
                 [](float,float,Rgb) {return Rgb{20,21,24};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(oval(x,y,rx,ry));},[](float,float,Rgb) {return Rgb{22,23,27};});
    // The chrome rim: bright along the top, dark reflections across the middle, lit at the foot.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(oval(x,y,rx-3,ry-3));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-n.y)/n.h);
        Rgb c=t<0.25f ? mix(Rgb{248,249,252},Rgb{110,114,124},t/0.25f)
            : t<0.75f ? mix(Rgb{110,114,124},Rgb{60,62,70},(t-0.25f)/0.5f)
                      : mix(Rgb{60,62,70},Rgb{236,238,243},(t-0.75f)/0.25f);
        return c*(1-0.3f*navigatorHeld(n,x,y,pressed));
    });
    // The pad: satin silver, dished, a faint cross through its middle.
    const float px=rx-18,py=ry-12;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(oval(x,y,px+1.5f,py+1.5f));},[](float,float,Rgb) {return Rgb{70,72,80};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(oval(x,y,px,py));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-cy+py)/(2*py));
        Rgb c=mix(Rgb{232,234,238},Rgb{196,199,205},t)+Rgb{2,2,2}*speckle(x,y);
        c=c*(1-0.05f*std::exp(-std::pow(std::hypot((x-cx)/px,(y-cy)/py)-0.55f,2.f)/0.04f));
        c=mix(c*0.8f,c,clamp01(-oval(x,y,px,py)/3));
        const bool centre=(pressed&deviceKeyBit(keyIdSelect))!=0 && oval(x,y,24,13)<0;
        return c*(1-0.3f*navigatorHeld(n,x,y,pressed))*(centre ? 0.72f : 1.f);
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        const float u=std::fabs(x-cx),v=std::fabs(y-cy);
        const float h=u>16 && u<px-14 ? v : 1e9f,vv=v>9 && v<py-8 ? u : 1e9f;
        return canvas.edge(std::min(h,vv)-0.7f)*0.4f;
    },[](float,float,Rgb) {return Rgb{150,154,162};});
}

// HP Jornada 545 and 548: one metallic body colour to rounded lower corners past the strip's
// sides, the dark rubber edge under them, dark glossy oval keys with light icons.
struct Jornada540Look { Rgb top, bottom, key; };
const Jornada540Look jornada548Look{Rgb{140,143,149},Rgb{114,117,123},Rgb{44,46,52}};
// The 545 charcoal, from a photo.
const Jornada540Look jornada545Look{Rgb{88,90,94},Rgb{80,82,86},Rgb{36,37,40}};

// A dark glossy oval key filling its rectangle: a shadow, a seam, a lit top and a light icon.
void paintGlossOvalKey(Canvas& canvas, const SDL_Rect& r, bool held, DeviceControlIcon icon, float iconScale, Rgb key) {
    const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f,ax=r.w*0.5f,ay=r.h*0.5f,sink=held ? 0.8f : 0;
    auto oval=[&](float x,float y,float a,float b) {
        const float e=ellipse(x-cx,y-cy,a,b);
        return (x-cx)*(x-cx)/(a*a)+(y-cy)*(y-cy)/(b*b)>1 ? e : -e;
    };
    const float x0=r.x-5,y0=r.y-5,x1=r.x+r.w+5,y1=r.y+r.h+7;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2.5f-oval(x,y-2.2f,ax,ay))/5)*0.5f;},
                 [](float,float,Rgb) {return Rgb{10,10,12};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(oval(x,y,ax,ay));},[](float,float,Rgb) {return Rgb{18,18,21};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(oval(x,y-sink,ax-1.6f,ay-1.6f));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-r.y-sink)/r.h);
        Rgb c=mix(key*1.5f,key*0.8f,t);
        const float g=std::hypot((x-cx)/(ax*0.6f),(y-cy-sink+ay*0.45f)/(ay*0.3f));
        c=c+Rgb{70,72,78}*std::pow(clamp01(1-g),1.5f);
        return held ? c*0.6f : c;
    });
    const Rgb ink=held ? Rgb{120,122,128} : Rgb{214,216,222};
    const float reach=11*iconScale,icy=cy+sink+1;
    canvas.paint(cx-reach,icy-reach,cx+reach,icy+reach,[&](float x,float y) {
        const float u=(x-cx)/iconScale,v=(y-icy)/iconScale;
        const float d=icon==DeviceControlIcon::power
                          ? std::min(arc(u,v,0,1,7,degrees(-51),degrees(231)),segment(u,v,0,-7.5f,0,0.5f))-0.5f
                          : iconDistance(icon,u,v);
        return canvas.edge(d*iconScale-0.6f*iconScale);
    },[&](float,float,Rgb) {return ink;});
}

void paintJornada540Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                             const Jornada540Look& look) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float L=ox-80.f,R=ox+profile.width+80.f,B=330;
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(roundedChinDistance(x,y,L+3,R-3,B+8,72,72));},
                 [&](float x,float y,Rgb) {return Rgb{40,41,45}+Rgb{2,2,2}*speckle(x,y);});
    paintChinBody(canvas,W,H,L,R,B,70,70,look.top,look.bottom,5);
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.5f)*0.85f;},[](float,float,Rgb) {return Rgb{30,31,35};});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        SDL_Rect r=b.bounds;r.x+=ox;
        paintGlossOvalKey(canvas,r,down(b.key),b.icon,b.key==keyIdPower ? 0.9f : 1.35f,look.key);
    }
}

// Clamshell keyboards (HP Jornada 720 and 728, NEC MobilePro 900): what's printed on each key, in
// profile order. face is the main legend, upper a second one above it (the shifted character, or
// the word under an arrow); a mark is drawn instead of or beside the text.
// digit is a phone key's number with its letters small beside it, label a word shrunk to fit the
// key, bar a soft key's line in the fn colour.
// The Nokia 9210/9110 front: handset (Call, in the lock colour) and handsetDown (End, alt), thin
// chevronUp and chevronDown, nokiaMenu (a blue disc in quarters) and powerRing (red), all centred
// on the key's face. phoneDigit is a bold digit with bold letters beside it on one baseline,
// phoneDigitRaised a bold digit with small thin letters level with its top; in their upper text
// \x01 is the voicemail mark, \x02 the space mark and \x03 the shift mark.
enum class ClamMark { none, icon, sheet, backspace, enter, shift, up, down, left, right, window, record, sunDown,
                      sunUp, slides, digit, label, bar, tab, corner, handset, handsetDown, chevronUp, chevronDown,
                      nokiaMenu, powerRing, phoneDigit, phoneDigitRaised };
enum class ClamInk { plain, fn, lock, alt };
struct ClamLegend {
    const char* face; const char* upper; ClamMark mark{ClamMark::none}; ClamInk ink{ClamInk::plain};
    DeviceControlIcon icon{DeviceControlIcon::legend};
};
struct ClamKeyboardLook {
    Rgb body, deck, well;
    SilverKeyLook key;
    Rgb fn, lock, alt;
    // Strength of the shadow each key casts on the body; flat keys set in a plate take little.
    float shadow{0.55f};
    // A key's second symbol sits small to the right of its main one (the 9300's "1 !"), not above it.
    bool sideLegends{false};
    // Largest legend scale; print grows with the key's height up to it (1 at a key 33 units high).
    float legendMax{1};
    // Scale for keys with two characters (a digit and its shifted symbol).
    float pairScale{1};
};
using CM=ClamMark;
using CI=ClamInk;
const ClamLegend jornada720Legends[73]={
    {"esc",""},
    {"","",CM::icon,CI::plain,DeviceControlIcon::web},{"","",CM::icon,CI::plain,DeviceControlIcon::inbox},
    {"","",CM::icon,CI::plain,DeviceControlIcon::memo},{"","",CM::icon,CI::plain,DeviceControlIcon::contacts},
    {"","",CM::icon,CI::plain,DeviceControlIcon::tasks},{"","",CM::icon,CI::plain,DeviceControlIcon::calendarGrid},
    {"","",CM::icon,CI::plain,DeviceControlIcon::photos},{"","",CM::icon,CI::plain,DeviceControlIcon::files},
    {"","",CM::icon,CI::plain,DeviceControlIcon::favorites},{"","",CM::sheet},
    {"","",CM::icon,CI::plain,DeviceControlIcon::notes},{"on/off",""},
    {"1","!"},{"2","@"},{"3","#"},{"4","$"},{"5","%"},{"6","^"},{"7","&"},{"8","*"},{"9","("},{"0",")"},
    {"-","_"},{"=","+"},{"","",CM::backspace},
    {"","",CM::record},
    {"Q",""},{"W",""},{"E",""},{"R",""},{"T",""},{"Y",""},{"U",""},{"I",""},{"O",""},{"P",""},{"\\","|"},
    {"enter","",CM::enter},
    {"tab",""},{"A",""},{"S",""},{"D",""},{"F",""},{"G",""},{"H",""},{"J",""},{"K",""},{"L",""},{";",":"},{"'","\""},
    {"shift","caps",CM::shift},{"Z",""},{"X",""},{"C",""},{"V",""},{"B",""},{"N",""},{"M",""},{",","<"},{".",">"},
    {"pg up","",CM::up,CI::fn},{"shift","",CM::shift},
    {"ctrl","num"},{"","",CM::window},{"alt","",CM::none,CI::alt},{"fn","",CM::none,CI::lock},{"",""},{"/","?"},
    {"del",""},{"home","",CM::left,CI::fn},{"pg dn","",CM::down,CI::fn},{"end","",CM::right,CI::fn},
};
const ClamLegend mobilePro900Legends[78]={
    {"Esc",""},{"`","~"},
    {"","",CM::icon,CI::plain,DeviceControlIcon::inbox},{"","",CM::icon,CI::plain,DeviceControlIcon::web},
    {"","",CM::icon,CI::plain,DeviceControlIcon::calendarGrid},{"","",CM::icon,CI::plain,DeviceControlIcon::contacts},
    {"","",CM::icon,CI::plain,DeviceControlIcon::tasks},{"","",CM::icon,CI::plain,DeviceControlIcon::notes},
    {"","",CM::sheet},{"","",CM::slides},{"","",CM::icon,CI::plain,DeviceControlIcon::memo},
    {"","",CM::icon,CI::plain,DeviceControlIcon::files},
    {"","",CM::sunDown},{"","",CM::sunUp},{"Del",""},{"Power",""},
    {"1","!"},{"2","@"},{"3","#"},{"4","$"},{"5","%"},{"6","^"},{"7","&"},{"8","*"},{"9","("},{"0",")"},
    {"-","_"},{"=","+"},{"Back","",CM::backspace},
    {"Tab",""},{"Q",""},{"W",""},{"E",""},{"R",""},{"T",""},{"Y",""},{"U",""},{"I",""},{"O",""},{"P",""},
    {"[","{"},{"]","}"},{"\\","|"},
    {"Caps",""},{"A",""},{"S",""},{"D",""},{"F",""},{"G",""},{"H",""},{"J",""},{"K",""},{"L",""},{";",":"},{"'","\""},
    {"Enter","",CM::enter},
    {"Shift","",CM::shift},{"Z",""},{"X",""},{"C",""},{"V",""},{"B",""},{"N",""},{"M",""},{",","<"},{".",">"},{"/","?"},
    {"Shift","Num",CM::shift},
    {"Ctrl",""},{"","",CM::window},{"Alt","",CM::none,CI::alt},{"Fn","",CM::none,CI::fn},{"",""},{"Alt","",CM::none,CI::alt},
    {"Home","",CM::left,CI::fn},{"PgUp","",CM::up,CI::fn},{"PgDn","",CM::down,CI::fn},{"End","",CM::right,CI::fn},
};

// Draws every keyboard key of a clamshell with its legend. Text is upright in the keyboard's
// sans; sizes follow the key's height so the short top row gets smaller print. Keys useSecond
// picks (by profile index) take the second key look, like the Velo's dark wide keys.
// Keys with a shape (parts of a rocker) are left to the caller; section picks the keys drawn.
void paintClamKeys(Canvas& canvas, const DeviceControlProfile& profile, int ox, DeviceKeyMask pressed,
                   const ClamLegend* legends, size_t count, const ClamKeyboardLook& look,
                   const SilverKeyLook* second=nullptr, bool (*useSecond)(size_t)=nullptr,
                   DeviceControlSection section=DeviceControlSection::keyboard,
                   const SilverKeyLook* third=nullptr, bool (*useThird)(size_t)=nullptr,
                   float (*keyDistance)(size_t,const SDL_Rect&,float,float,float)=nullptr) {
    auto text=[&](const char* t,float gx,float gy,float size,float weight,Rgb colour) {
        const float hw=tg50TextWidth(t,size)*0.5f+2;
        canvas.paint(gx-hw,gy-2*size-1,gx+hw,gy+8*size+1,[&](float x,float y) {
            return canvas.edge(tg50TextDistance(t,x-gx,y-gy,size)-weight);
        },[&](float,float,Rgb) {return colour;});
    };
    // A mark drawn at the look's legend scale, or at scale g where it is sized from the key already.
    auto mark=[&](float gx,float gy,float reach,Rgb colour,auto distance,float g=0) {
        if(g<=0)g=look.legendMax;
        reach*=g;
        canvas.paint(gx-reach,gy-reach,gx+reach,gy+reach,[&](float x,float y) {
            return canvas.edge(distance((x-gx)/g,(y-gy)/g)*g);
        },[&](float,float,Rgb) {return colour;});
    };
    auto arrow=[&](float u,float v,float dx,float dy,float s) {
        const float a=(u*dx+v*dy)/s,b=(-u*dy+v*dx)/s;
        return std::max(-a-3.4f,a*0.62f+std::fabs(b)*0.8f-2.1f)*s;
    };
    for(size_t i=0;i<profile.count && i<count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=section || b.shape.w>0)continue;
        const auto& legend=legends[i];
        SDL_Rect r=b.bounds;r.x+=ox;
        const bool held=(pressed&deviceKeyBit(b.key))!=0;
        const float kc=deviceButtonCorner(profile,b);
        auto kd=[&](float x,float y) {
            if(keyDistance)return keyDistance(i,b.bounds,kc,x-ox,y);
            return deviceRoundedDistance(r,kc,x,y);
        };
        if(look.shadow>0)canvas.paint(r.x-2,r.y,r.x+r.w+3,r.y+r.h+4,[&](float x,float y) {
            return clamp01(0.5f-kd(x-0.8f,y-1.8f)/2.2f)*look.shadow;
        },[](float,float,Rgb) {return Rgb{6,6,8};});
        const SilverKeyLook& kl=third && useThird(i) ? *third : second && useSecond(i) ? *second : look.key;
        paintSilverKeyShape(canvas,r,kd,held,b.icon,1,kl,false);
        const float sink=held ? 0.7f : 0,kx=r.x+r.w*0.5f,ky=r.y+r.h*0.5f+sink,s=std::min(look.legendMax,r.h/33.f);
        // Icons on the short top row fill most of the key's height; units finer than a pixel allow bigger ones.
        const float k=std::min(0.75f*profile.unit,r.h/24.f);
        Rgb ink=held ? kl.inkHeld : kl.ink;
        Rgb face=legend.ink==CI::fn ? look.fn : legend.ink==CI::lock ? look.lock : legend.ink==CI::alt ? look.alt : ink;
        if(held)face=face*0.8f+kl.faceBottom*0.2f;
        const size_t faceLen=std::strlen(legend.face);
        // The middle of the key's face, for marks that follow a curved or wedge-shaped key.
        std::optional<std::array<float,2>> centre;
        auto faceCentre=[&] {
            if(centre)return *centre;
            float sx=0,sy=0,n=0;
            for(float y=r.y-6;y<=r.y+r.h+6;y+=1)for(float x=r.x-6;x<=r.x+r.w+6;x+=1)
                if(kd(x,y)<-2)sx+=x,sy+=y,n+=1;
            centre=n>0 ? std::array<float,2>{sx/n,sy/n+sink} : std::array<float,2>{kx,ky};
            return *centre;
        };
        auto fill=[&](float x0,float y0,float x1,float y1,Rgb colour,auto distance) {
            canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(distance(x,y));},
                         [&](float,float,Rgb) {return colour;});
        };
        // The mark.
        switch(legend.mark) {
            case CM::handset: case CM::handsetDown: {
                // A handset about 0.3 of the key wide: a straight handle with an ear and mouth piece on
                // one side of each end. Call's is lifted and turned clockwise with the pieces down and to
                // the left; End's hangs on a cradle, tipped up to the right.
                const auto c=faceCentre();
                const bool call=legend.mark==CM::handset;
                const float a=call ? 0.6f : -0.26f,ca=std::cos(a),sa=std::sin(a),z=r.w/62.f;
                const float cx=c[0],cy=c[1]+(call ? 0.5f : -0.5f)*z;
                fill(cx-16*z,cy-16*z,cx+16*z,cy+16*z,face,[&](float x,float y) {
                    const float u0=(x-cx)/z,v0=(y-cy)/z,u=u0*ca+v0*sa,v=-u0*sa+v0*ca+(call ? 0.f : 1.8f);
                    float d=segment(u,v,-6,-1.4f,6,-1.4f)-1.1f;
                    // The pieces: rounded pads a fifth of the length wide, their outer corners pulled out.
                    for(float sx:{-1.f,1.f}) {
                        const std::array<std::array<float,2>,4> pad{{{sx*5.6f,-1.8f},{sx*8.2f,-1.8f},{sx*8.9f,2.2f},{sx*5.9f,2.2f}}};
                        d=std::min(d,polygon(u,v,pad)-0.7f);
                    }
                    // The cradle: a block between the pieces, under the handle.
                    if(!call)d=std::min(d,box(u,v,-3,1.4f,3,3.8f)-0.7f);
                    return d*z;
                });
                break;
            }
            case CM::chevronUp: case CM::chevronDown: {
                // A thin chevron in a colour between the print and the key, like a mark printed on silver.
                const auto c=faceCentre();
                const float sy=legend.mark==CM::chevronUp ? 1.f : -1.f;
                // Light print on dark keys stands out more than dark print on silver.
                const bool light=ink.r+ink.g+ink.b>kl.faceTop.r+kl.faceTop.g+kl.faceTop.b;
                const Rgb col=mix(kl.faceTop,ink,light ? 0.8f : 0.45f);
                fill(c[0]-8,c[1]-6,c[0]+8,c[1]+6,col,[&](float x,float y) {
                    const float u=x-c[0],v=(y-c[1])*sy;
                    return std::min(segment(u,v,-3.6f,1.6f,0,-1.8f),segment(u,v,3.6f,1.6f,0,-1.8f))-0.55f;
                });
                break;
            }
            case CM::nokiaMenu: {
                // Nokia's menu mark: a blue disc cut into quarters by a white cross, the top left quarter white.
                const auto c=faceCentre();
                const float R=std::min(r.w,r.h)*0.2f,w=R*0.13f;
                const Rgb blue=Rgb{40,128,196}*(held ? 0.75f : 1.f),white=Rgb{226,230,236}*(held ? 0.75f : 1.f);
                fill(c[0]-R-2,c[1]-R-2,c[0]+R+2,c[1]+R+2,white,[&](float x,float y) {return std::hypot(x-c[0],y-c[1])-R;});
                fill(c[0]-R-2,c[1]-R-2,c[0]+R+2,c[1]+R+2,blue,[&](float x,float y) {
                    const float u=x-c[0],v=y-c[1];
                    float d=std::max({std::hypot(u,v)-R+w,w-std::fabs(u),w-std::fabs(v)});
                    return std::max(d,-std::max(u,v));
                });
                break;
            }
            case CM::powerRing: {
                // A power symbol: a ring open at the top with a bar down into it.
                const auto c=faceCentre();
                const float R=std::min(r.w,r.h)*0.17f,w=R*0.17f;
                const Rgb red=Rgb{214,56,48}*(held ? 0.75f : 1.f);
                fill(c[0]-R-3,c[1]-R-3,c[0]+R+3,c[1]+R+3,red,[&](float x,float y) {
                    const float u=x-c[0],v=y-c[1];
                    float ring=std::fabs(std::hypot(u,v)-R)-w;
                    // Open in a cone across the top, where the bar comes in.
                    ring=std::max(ring,-v*0.75f-std::fabs(u)+w*1.5f);
                    return std::min(ring,segment(u,v,0,-R*1.15f,0,-R*0.15f)-w);
                });
                break;
            }
            case CM::phoneDigit: case CM::phoneDigitRaised: {
                // The digit, then the run beside it: letters and marks on the digit's baseline, or for the
                // raised kind small thin ones level with the digit's top. Centred on the key's face as a pair.
                const bool raised=legend.mark==CM::phoneDigitRaised;
                const auto c=faceCentre();
                const float D=r.h*0.065f,L=raised ? D*0.6f : D*0.78f;
                const float dw=0.6f*D,lw=raised ? 0.32f*L+0.1f : 0.55f*L;
                auto itemWidth=[&](char ch) {
                    if(ch=='\x01')return 6.6f*L;
                    if(ch=='\x02')return 4.4f*L;
                    if(ch=='\x03')return 4.8f*L;
                    const char t[2]={ch,0};
                    return tg50TextWidth(t,L);
                };
                const float nw=tg50TextWidth(legend.face,D),gap=raised ? 1.2f*D : 1.4f*D;
                float runW=0;
                for(const char* p=legend.upper;*p;++p)runW+=itemWidth(*p)+(p[1] ? 1.8f*L : 0);
                const float total=nw+(runW>0 ? gap+runW : 0),left=c[0]-total*0.5f;
                const float top=c[1]-3*D,base=top+6*D,runBase=raised ? top+6*L : base;
                text(legend.face,left+nw*0.5f,top,D,dw,face);
                float pen=left+nw+gap;
                for(const char* p=legend.upper;*p;++p) {
                    const char ch=*p;
                    const float w=itemWidth(ch),x0=pen;
                    if(ch=='\x01') {
                        // Voicemail: two rings joined along their feet.
                        const float R=1.3f*L,y=runBase-R-lw;
                        fill(x0-2,y-R-3,x0+w+2,runBase+2,look.fn*(held ? 0.8f : 1.f),[&](float x,float yy) {
                            float d=std::fabs(std::hypot(x-x0-R-lw,yy-y)-R)-lw;
                            d=std::min(d,std::fabs(std::hypot(x-x0-w+R+lw,yy-y)-R)-lw);
                            return std::min(d,segment(x,yy,x0+R+lw,y+R,x0+w-R-lw,y+R)-lw);
                        });
                    } else if(ch=='\x02') {
                        // Space: a line along the baseline turned up at both ends.
                        const float h=2.2f*L;
                        fill(x0-2,runBase-h-2,x0+w+2,runBase+2,face,[&](float x,float y) {
                            float d=segment(x,y,x0+lw,runBase-lw,x0+w-lw,runBase-lw);
                            d=std::min(d,segment(x,y,x0+lw,runBase-h,x0+lw,runBase-lw));
                            return std::min(d,segment(x,y,x0+w-lw,runBase-h,x0+w-lw,runBase-lw))-lw;
                        });
                    } else if(ch=='\x03') {
                        // Shift: an outlined arrow pointing up.
                        const float h=5.4f*L,b=runBase-lw*0.5f;
                        const std::array<std::array<float,2>,7> a{{{x0+w*0.5f,b-h},{x0+w,b-h*0.48f},{x0+w*0.73f,b-h*0.48f},
                            {x0+w*0.73f,b},{x0+w*0.27f,b},{x0+w*0.27f,b-h*0.48f},{x0,b-h*0.48f}}};
                        fill(x0-2,b-h-2,x0+w+2,b+2,face,[&](float x,float y) {return std::fabs(polygon(x,y,a))-lw*0.8f;});
                    } else {
                        const char t[2]={ch,0};
                        text(t,x0+w*0.5f,runBase-6*L,L,lw,face);
                    }
                    pen+=w+1.8f*L;
                }
                break;
            }
            case CM::icon:
                mark(kx,ky,11*k,legend.ink==CI::plain ? ink : face,
                     [&](float u,float v) {return iconDistance(legend.icon,u/k,v/k)*k-0.45f;});
                break;
            case CM::bar:
                mark(kx,ky,r.w*0.3f,face,[&](float u,float v) {return segment(u,v,-r.w*0.22f,0,r.w*0.22f,0)-1.2f;},1);
                break;
            case CM::corner: {
                // A line round one corner, the corner named by upper ("tl", "br" etc.), as on the E90.
                const float sx=legend.upper[1]=='l' ? -1.f : 1.f,sy=legend.upper[0]=='t' ? -1.f : 1.f;
                const float cx=sx*r.w*0.225f,cy=sy*r.h*0.225f;
                mark(kx,ky,std::max(r.w,r.h)*0.5f,face,[&](float u,float v) {
                    return std::min(segment(u,v,cx,cy,cx-sx*r.w*0.45f,cy),segment(u,v,cx,cy,cx,cy-sy*r.h*0.45f))-1.3f;
                },1);
                break;
            }
            case CM::sheet:
                // A spreadsheet: a box ruled into cells.
                mark(kx,ky,10,ink,[&](float u,float v) {
                    float d=std::fabs(box(u,v,-6*k,-4.5f*k,6*k,4.5f*k))-0.6f;
                    d=std::min(d,std::max(std::fabs(u)-6*k,std::fabs(v+1.5f*k)-0.45f));
                    d=std::min(d,std::max(std::fabs(u)-6*k,std::fabs(v-1.5f*k)-0.45f));
                    d=std::min(d,std::max(std::fabs(v)-4.5f*k,std::fabs(u+2*k)-0.45f));
                    return std::min(d,std::max(std::fabs(v)-4.5f*k,std::fabs(u-2*k)-0.45f));
                });
                break;
            case CM::slides:
                // A slide on a stand.
                mark(kx,ky,10,ink,[&](float u,float v) {
                    float d=std::fabs(box(u,v,-6*k,-5*k,6*k,2*k))-0.6f;
                    d=std::min(d,segment(u,v,0,2*k,-3*k,5.5f*k)-0.55f);
                    return std::min(d,segment(u,v,0,2*k,3*k,5.5f*k)-0.55f);
                });
                break;
            case CM::backspace:
                mark(faceLen ? kx+r.w*0.18f : kx,ky+(faceLen ? 4 : 0),12,face,[&](float u,float v) {
                    return std::min(segment(u,v,-6,0,8,0)-1.1f,arrow(u+6,v,-1,0,1.1f));
                });
                break;
            case CM::enter:
                mark(kx+r.w*0.12f,ky+(r.h>40 ? 8 : 5),12,face,[&](float u,float v) {
                    float d=segment(u,v,6,-5,6,1)-1;
                    d=std::min(d,segment(u,v,6,1,-4,1)-1);
                    return std::min(d,arrow(u+4,v-1,-1,0,0.9f));
                });
                break;
            case CM::shift:
                mark(faceLen>3 && legend.upper[0] ? kx-r.w*0.3f : kx+tg50TextWidth(legend.face,1.05f*s)*0.5f+6,ky+3,9,ink,
                     [&](float u,float v) {
                    const std::array<std::array<float,2>,7> a{{{0,-5},{5.6f,0.2f},{2.3f,0.2f},{2.3f,4.4f},{-2.3f,4.4f},{-2.3f,0.2f},{-5.6f,0.2f}}};
                    return std::fabs(polygon(u,v,a))-0.55f;
                });
                break;
            case CM::up: case CM::down: case CM::left: case CM::right: {
                const float dx=legend.mark==CM::left ? -1 : legend.mark==CM::right ? 1 : 0;
                const float dy=legend.mark==CM::up ? -1 : legend.mark==CM::down ? 1 : 0;
                mark(kx,ky-6*s,9,ink,[&](float u,float v) {return arrow(u,v,dx,dy,1.1f);});
                break;
            }
            case CM::tab:
                // Tab: an arrow to a bar over an arrow back to a bar.
                mark(kx,ky,12*s+4,face,[&](float u,float v) {
                    const float a=7*s,b=3*s;
                    float d=std::min(segment(u,v,-a,-b,a-1,-b)-0.7f,segment(u,v,a,-b-3*s,a,-b+3*s)-0.7f);
                    d=std::min(d,arrow(u-a+1.5f*s,v+b,1,0,0.8f*s));
                    d=std::min(d,std::min(segment(u,v,-a+1,b,a,b)-0.7f,segment(u,v,-a,b-3*s,-a,b+3*s)-0.7f));
                    return std::min(d,arrow(u+a-1.5f*s,v-b,-1,0,0.8f*s));
                });
                break;
            case CM::window:
                mark(kx,ky,9,ink,[&](float u,float v) {
                    float d=1e9f;
                    for(float a:{-1.f,1.f})for(float c:{-1.f,1.f})
                        d=std::min(d,box(u,v,a*2.9f-2.3f,c*2.6f-2.1f,a*2.9f+2.3f,c*2.6f+2.1f));
                    return d;
                });
                break;
            case CM::record:
                mark(kx,ky-3,6,Rgb{190,40,36}*(held ? 0.7f : 1.f),[&](float u,float v) {return std::hypot(u,v)-3.2f;});
                break;
            case CM::sunDown: case CM::sunUp:
                mark(kx-3,ky,9,ink,[&](float u,float v) {
                    float d=std::fabs(std::hypot(u,v)-2.6f)-0.5f;
                    for(int k=0;k<8;++k) {
                        const float a=k*0.785398f;
                        d=std::min(d,segment(u,v,std::cos(a)*4.4f,std::sin(a)*4.4f,std::cos(a)*6,std::sin(a)*6)-0.5f);
                    }
                    return d;
                });
                mark(kx+7,ky,4,ink,[&](float u,float v) {
                    float d=segment(u,v,-2,0,2,0)-0.55f;
                    return legend.mark==CM::sunUp ? std::min(d,segment(u,v,0,-2,0,2)-0.55f) : d;
                });
                break;
            default: break;
        }
        // The text.
        if(legend.mark==CM::corner || legend.mark>=CM::handset)continue;
        const bool arrowKey=legend.mark==CM::up || legend.mark==CM::down || legend.mark==CM::left || legend.mark==CM::right;
        if(arrowKey) {
            text(legend.face,kx,ky+2.5f*s,0.9f*s,0.5f,face);
        } else if(legend.mark==CM::shift && *legend.upper) {
            text(legend.upper,kx+3,ky-11*s,0.9f*s,0.5f,look.lock);
            text(legend.face,kx+3,ky+1*s,0.95f*s,0.55f,face);
        } else if(legend.mark==CM::digit) {
            // The number left of centre, the letters smaller to its right.
            const float size=std::min({r.h/12.f,r.w/11.f,3*look.legendMax}),small=size*0.6f;
            const float nw=tg50TextWidth(legend.face,size),lw=*legend.upper ? tg50TextWidth(legend.upper,small) : 0;
            const float left=kx-(nw+lw+(lw>0 ? 3 : 0))*0.5f;
            text(legend.face,left+nw*0.5f,ky-3*size,size,0.12f*size+0.35f,face);
            if(lw>0)text(legend.upper,left+nw+3+lw*0.5f,ky-0.6f*size,small,0.08f*size+0.3f,face);
        } else if(legend.mark==CM::label) {
            // Small print: about the shift key's on a key 30 units high, smaller where the word is long.
            const float size=std::min({r.h/13.f,std::max(1.f,r.h/30.f)*std::max(1.f,look.legendMax*0.8f),(r.w-6)/std::max(1.f,tg50TextWidth(legend.face,1))});
            text(legend.face,kx,ky-3*size,size,0.12f*size+0.38f,face);
        } else if(legend.mark==CM::enter) {
            text(legend.face,kx,ky-(r.h>40 ? 18 : 11),0.95f*s,0.55f,face);
        } else if(legend.mark==CM::backspace) {
            if(faceLen)text(legend.face,kx-r.w*0.12f,ky-10,0.9f*s,0.5f,face);
        } else if(legend.mark==CM::shift) {
            text(legend.face,kx-5,ky-3,0.95f*s,0.55f,face);
        } else if(*legend.upper && faceLen<=1 && look.sideLegends) {
            const float z=std::max(s,std::min(1.3f,r.h/36.f)),big=std::max(look.legendMax>1 ? 1.25f : 1.f,look.pairScale);
            text(legend.face,kx-r.w*0.16f,ky-6*z*big,1.25f*z*big,0.6f,face);
            text(legend.upper,kx+r.w*0.2f,ky-9*z*big,0.95f*z*big,0.5f,face);
        } else if(*legend.upper && faceLen<=1) {
            const float p=look.pairScale;
            text(legend.upper,kx-5,ky-(12+(p-1)*2)*s,1.15f*s*p,0.6f,face);
            text(legend.face,kx-5,ky+(1+(p-1)*2)*s,1.15f*s*p,0.6f,face);
        } else if(*legend.upper) {
            text(legend.upper,kx,ky-11*s,0.9f*s,0.5f,look.lock);
            text(legend.face,kx,ky+1*s,0.95f*s,0.55f,face);
        } else if(faceLen>1) {
            text(legend.face,kx,ky-3*s,(r.h<24 ? 0.85f : 1.0f)*std::max(s,0.8f),0.55f,face);
        } else if(faceLen) {
            text(legend.face,kx,ky-5.5f*s,1.8f*s,0.85f,face);
        }
    }
}

// The base under a clamshell's lid: the lid's lower edge, the hinge barrel shaded as a cylinder
// with its shadow, the deck to rounded front corners and a darker keyboard well.
void paintClamBase(Canvas& canvas, const DeviceControlProfile& profile, int width, const ClamKeyboardLook& look,
                   float hingeTop, float hingeBottom, float wellTop, float wellBottom, float barrel, Rgb barrelColour) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    const float L=ox,R=ox+profile.width,cx=(L+R)*0.5f;
    auto grain=[&](float x,float y) {return Rgb{2.5f,2.5f,2.5f}*speckle(x,y);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{14,14,16};});
    const SDL_Rect deck{int(L),-20,profile.width,int(H-2)+20};
    canvas.paint(L,0,R,H,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(deck,16,x,y));},[&](float x,float y,Rgb) {
        Rgb c=look.deck*(0.96f+0.06f*clamp01(y/H))+grain(x,y);
        // The front edge rolls under.
        return c*(1-0.35f*clamp01((y-(H-10))/8));
    });
    // The lid's lower edge.
    canvas.paint(L,0,R,hingeTop,[&](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return look.body*(1.05f-0.25f*clamp01(y/hingeTop))+grain(x,y);
    });
    canvas.paint(L,0,R,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{10,10,12};});
    // The hinge: the whole width in the body colour, with a lighter barrel in its middle if given.
    auto cylinder=[&](float x,float y,Rgb base) {
        const float t=clamp01((y-hingeTop)/(hingeBottom-hingeTop));
        return base*(0.5f+0.65f*std::pow(std::sin(t*3.14159265f),0.7f)-0.2f*t+0.15f*clamp01(1-std::fabs(t-0.3f)*6))+grain(x,y);
    };
    canvas.paint(L,hingeBottom-1,R,hingeBottom+4,[&](float,float y) {return clamp01((hingeBottom+4-y)/5)*0.6f;},
                 [](float,float,Rgb) {return Rgb{6,6,8};});
    canvas.paint(L,hingeTop,R,hingeBottom,[&](float,float) {return 1.f;},[&](float x,float y,Rgb) {return cylinder(x,y,look.body);});
    if(barrel>0) {
        const SDL_Rect b{int(cx-barrel*0.5f),int(hingeTop+1),int(barrel),int(hingeBottom-hingeTop-2)};
        canvas.paint(b.x-2,b.y-1,b.x+b.w+2,b.y+b.h+1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(b,4,x,y));},
                     [&](float x,float y,Rgb) {return cylinder(x,y,barrelColour);});
        for(float bx:{float(b.x),float(b.x+b.w)})
            canvas.paint(bx-1.5f,b.y,bx+1.5f,b.y+b.h,[&](float x,float) {return canvas.edge(std::fabs(x-bx)-0.5f)*0.7f;},
                         [](float,float,Rgb) {return Rgb{12,12,14};});
    }
    // The keyboard well, shadowed under its top edge.
    const SDL_Rect well{int(L+8),int(wellTop),profile.width-16,int(wellBottom-wellTop)};
    auto wd=[&](float x,float y) {return deviceRoundedDistance(well,8,x,y);};
    canvas.paint(well.x-2,well.y-2,well.x+well.w+2,well.y+well.h+2,[&](float x,float y) {return canvas.edge(wd(x,y)-1.2f);},
                 [&](float,float y,Rgb) {return mix(look.deck*0.5f,look.deck*1.2f,clamp01((y-well.y)/well.h*1.3f));});
    canvas.paint(well.x,well.y,well.x+well.w,well.y+well.h,[&](float x,float y) {return canvas.edge(wd(x,y));},
                 [&](float x,float y,Rgb) {return look.well*(1-0.35f*clamp01(1-(y-well.y)/5.f))+grain(x,y);});
}

// HP Jornada 720: navy all over, dark grey keys with white print. The 728 has a lilac silver lid
// and hinge over a charcoal deck with mid grey keys. Fn legends in blue, the lock and Fn words in
// yellow.
const ClamKeyboardLook jornada720Look{Rgb{36,42,66},Rgb{32,38,60},Rgb{20,24,38},
    SilverKeyLook{Rgb{12,14,20},Rgb{92,94,102},Rgb{62,64,70},Rgb{8,8,10},Rgb{60,66,90},Rgb{236,238,242},Rgb{190,192,198},
                  0.9f,0.72f,0.08f},
    Rgb{96,186,232},Rgb{226,200,80},Rgb{96,200,230}};
const ClamKeyboardLook jornada728Look{Rgb{168,166,182},Rgb{76,79,86},Rgb{40,42,47},
    SilverKeyLook{Rgb{24,25,28},Rgb{152,156,162},Rgb{118,122,128},Rgb{8,8,10},Rgb{136,140,146},Rgb{242,243,246},Rgb{200,202,206},
                  0.9f,0.72f,0.08f},
    Rgb{150,210,250},Rgb{246,222,110},Rgb{150,214,246}};
const ClamKeyboardLook jornada820Look{Rgb{62,64,75},Rgb{59,61,69},Rgb{34,35,39},
    SilverKeyLook{Rgb{25,25,28},Rgb{190,181,163},Rgb{153,145,130},Rgb{17,16,18},Rgb{151,143,130},
                  Rgb{36,33,29},Rgb{47,43,38},0.90f,0.73f,0.06f},
    Rgb{154,217,229},Rgb{244,211,129},Rgb{154,217,229}};
const SilverKeyLook jornada820ModifierLook{Rgb{20,21,26},Rgb{124,118,109},Rgb{91,86,80},Rgb{12,12,14},Rgb{104,98,89},
    Rgb{248,241,227},Rgb{219,209,193},0.89f,0.71f,0.07f};
const ClamLegend jornada820Legends[] = {
    {"Esc",""},
    {"","",CM::icon,CI::plain,DeviceControlIcon::inbox},{"","",CM::icon,CI::plain,DeviceControlIcon::web},
    {"","",CM::icon,CI::plain,DeviceControlIcon::calendar},{"","",CM::icon,CI::plain,DeviceControlIcon::contacts},
    {"","",CM::icon,CI::plain,DeviceControlIcon::tasks},{"","",CM::icon,CI::plain,DeviceControlIcon::notes},
    {"","",CM::sheet},{"","",CM::slides},
    {"","",CM::icon,CI::plain,DeviceControlIcon::phone},{"","",CM::icon,CI::plain,DeviceControlIcon::screen},
    {"","",CM::icon,CI::plain,DeviceControlIcon::media},{"On/off",""},
    {"1","!"},{"2","@"},{"3","#"},{"4","$"},{"5","%"},{"6","^"},{"7","&"},{"8","*"},{"9","("},{"0",")"},
    {"-","_"},{"=","+"},{"","",CM::backspace},
    {"Q",""},{"W",""},{"E",""},{"R",""},{"T",""},{"Y",""},{"U",""},{"I",""},{"O",""},{"P",""},
    {"[","{"},{"]","}"},{"\\","|"},
    {"Tab",""},{"A",""},{"S",""},{"D",""},{"F",""},{"G",""},{"H",""},{"J",""},{"K",""},{"L",""},
    {";",":"},{"'","\""},{"Enter","",CM::enter},
    {"Shift","Caps",CM::shift},{"Z",""},{"X",""},{"C",""},{"V",""},{"B",""},{"N",""},{"M",""},
    {",","<"},{".",">"},{"/","?"},{"Shift","",CM::shift},
    {"Ctrl","Num"},{"","",CM::window},{"Alt","",CM::none,CI::alt},{"\x60","~"},{"",""},
    {"Fn","",CM::none,CI::fn},{"Del",""},
    {"PgUp","",CM::up,CI::fn},{"Home","",CM::left,CI::fn},{"PgDn","",CM::down,CI::fn},{"End","",CM::right,CI::fn},
};
static_assert(std::size(jornada820Legends) == jornada820KeyCount);

bool jornada820Modifier(size_t key) {
    return key < 13 || key == 25 || key == 39 || key == 51 || key == 52 || (key >= 63 && key != 68);
}
// MobilePro 900, from a photo of a real one: slate navy-grey body, dark charcoal keys with white
// print, Fn, Alt and the arrows' words in teal.
const ClamKeyboardLook mobilePro900Look{Rgb{66,70,92},Rgb{60,64,86},Rgb{30,32,44},
    SilverKeyLook{Rgb{12,12,16},Rgb{84,86,94},Rgb{62,64,72},Rgb{8,8,10},Rgb{80,84,100},Rgb{234,236,240},Rgb{188,190,196},
                  0.9f,0.72f,0.08f},
    Rgb{80,192,196},Rgb{80,192,196},Rgb{80,192,196}};

void paintJornada720Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                             const DeviceControlView& view, const ClamKeyboardLook& look) {
    if(!view.keyboard)return;
    paintClamBase(canvas,profile,width,look,5,26,30,252,0,look.body);
    paintClamKeys(canvas,profile,(width-profile.width)/2,pressed,jornada720Legends,std::size(jornada720Legends),look);
}

void paintJornada820Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                             const DeviceControlView& view) {
    if (!view.keyboard) return;
    const auto& look = jornada820Look;
    const int ox = (width - profile.width) / 2;
    paintClamBase(canvas,profile,width,look,5,29,33,290,272,look.body*1.18f);
    const SDL_Rect arrows{ox+486,273,143,43};
    canvas.paint(arrows.x-1,arrows.y,arrows.x+arrows.w+1,arrows.y+arrows.h+1,
        [&](float x,float y) { return canvas.edge(deviceRoundedDistance(arrows,5,x,y)); },
        [&](float,float,Rgb) { return look.well; });
    paintClamKeys(canvas,profile,ox,pressed,jornada820Legends,std::size(jornada820Legends),look,
                  &jornada820ModifierLook,jornada820Modifier);

    SDL_Rect pad = jornada820Touchpad;
    pad.x += ox;
    const SDL_Rect rim{pad.x-6,pad.y-5,pad.w+12,pad.h+10};
    canvas.paint(rim.x,rim.y,rim.x+rim.w,rim.y+rim.h,
        [&](float x,float y) { return canvas.edge(deviceRoundedDistance(rim,6,x,y)); },
        [&](float,float y,Rgb) { return mix(Rgb{24,24,27},Rgb{89,87,83},clamp01((y-rim.y)/rim.h)); });
    canvas.paint(pad.x,pad.y,pad.x+pad.w,pad.y+pad.h,
        [&](float x,float y) { return canvas.edge(deviceRoundedDistance(pad,3,x,y)); },
        [&](float x,float y,Rgb) { return Rgb{64,62,59}+Rgb{3,3,3}*speckle(x,y); });
    for (size_t i = jornada820KeyCount; i < profile.count; ++i) {
        const auto& button = profile.buttons[i];
        SDL_Rect r = button.bounds;
        r.x += ox;
        const bool held = (pressed & deviceKeyBit(button.key)) != 0;
        paintSilverKey(canvas,r,button.corner,held,button.icon,1,jornada820ModifierLook,false);
    }

    // Short grille slots follow the arcs on the right palm rest.
    for (int row = -4; row <= 4; ++row) {
        const float y = 369 + row * 6;
        for (int slot = 0; slot < 5; ++slot) {
            const float x = ox + 529 + slot * 15 - row * row * 1.4f;
            canvas.paint(x-5,y-2,x+5,y+2,
                [=,&canvas](float px,float py) { return canvas.edge(segment(px,py,x-3,y,x+3,y)-0.9f); },
                [](float,float,Rgb) { return Rgb{18,19,23}; });
        }
    }
}

// MobilePro 790, from a colour photo: blue-grey charcoal body and hinge, light blue-grey keys
// with dark print, Fn legends in blue and Alt in green.
const ClamKeyboardLook mobilePro790Look{Rgb{74,82,98},Rgb{70,78,94},Rgb{40,45,56},
    SilverKeyLook{Rgb{22,25,32},Rgb{166,174,190},Rgb{134,142,158},Rgb{8,8,10},Rgb{110,118,134},Rgb{34,38,48},Rgb{30,33,42},
                  0.9f,0.72f,0.08f},
    Rgb{36,84,170},Rgb{36,84,170},Rgb{30,130,96}};

// MobilePro 750c, from a small colour photo: black body and hinge, dark slate keys with white
// print, Fn legends in blue.
const ClamKeyboardLook mobilePro750Look{Rgb{30,31,34},Rgb{32,33,36},Rgb{20,21,23},
    SilverKeyLook{Rgb{8,8,10},Rgb{78,84,94},Rgb{56,61,70},Rgb{8,8,10},Rgb{56,58,62},Rgb{232,234,238},Rgb{186,188,192},
                  0.9f,0.72f,0.08f},
    Rgb{70,150,230},Rgb{70,150,230},Rgb{232,234,238}};

// MobilePro 700, from a photo: black body and hinge, mid grey keys with dark print.
const ClamKeyboardLook mobilePro700Look{Rgb{28,29,32},Rgb{30,31,34},Rgb{18,19,21},
    SilverKeyLook{Rgb{8,8,10},Rgb{132,134,140},Rgb{106,108,114},Rgb{8,8,10},Rgb{60,62,66},Rgb{22,24,28},Rgb{20,22,26},
                  0.9f,0.72f,0.08f},
    Rgb{34,80,170},Rgb{34,80,170},Rgb{30,32,36}};

void paintMobilePro900Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                               const DeviceControlView& view) {
    if(!view.keyboard)return;
    const bool mp790=profile.style==DeviceControlStyle::mobilePro790;
    const bool mp750=profile.style==DeviceControlStyle::mobilePro750;
    const bool mp700=profile.style==DeviceControlStyle::mobilePro700;
    const auto& look=mp790 ? mobilePro790Look : mp750 ? mobilePro750Look : mp700 ? mobilePro700Look : mobilePro900Look;
    // The 790's, 750c's and 700's hinge barrels are in the body colour.
    paintClamBase(canvas,profile,width,look,5,24,27,248,mp790 || mp750 || mp700 ? 0 : 300,Rgb{176,178,184});
    paintClamKeys(canvas,profile,(width-profile.width)/2,pressed,mobilePro900Legends,std::size(mobilePro900Legends),look);
}

// NEC MobilePro 880, from a photo: black body, hinge and deck, light silver grey keys with dark
// print. GUESS: the blue Fn print.
const ClamKeyboardLook mobilePro880Look{Rgb{30,31,34},Rgb{26,27,30},Rgb{14,14,16},
    SilverKeyLook{Rgb{40,41,44},Rgb{196,198,202},Rgb{164,166,170},Rgb{8,8,10},Rgb{150,152,156},Rgb{36,38,42},Rgb{30,32,36},
                  0.9f,0.72f,0.08f},
    Rgb{40,90,180},Rgb{40,90,180},Rgb{36,38,42}};

void paintMobilePro880Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                               const DeviceControlView& view) {
    if(!view.keyboard)return;
    paintClamBase(canvas,profile,width,mobilePro880Look,6,30,34,310,0,mobilePro880Look.body);
    paintClamKeys(canvas,profile,(width-profile.width)/2,pressed,mobilePro900Legends,std::size(mobilePro900Legends),
                  mobilePro880Look);
}

// Nokia Communicators. Open: the lid's foot under the inner screen, the hinge and the keyboard deck
// with its keys, scaled from the real base to the strip's width; the command keys beside the
// screen in lid columns. Closed: the phone's front round the cover screen (the lid columns in the
// face colour) and the keypad under it. One colour per surface. Keys with a shape are parts of a
// rocker, drawn here as one key with the held part darker.
struct CommunicatorLook {
    // body is the lid (open) or the front (closed); deck the keyboard's base.
    ClamKeyboardLook board;
    // Application keys (open) or the soft key cluster (closed), and the keys beside the screen.
    SilverKeyLook second, lidKey;
    Rgb hinge;
    // Strip rows: the lid's foot ends at lidFoot and the hinge at hingeBottom, where the deck starts.
    float lidFoot, hingeBottom;
    // A third key colour where the art's third() picks it, like the 9000's dark function keys.
    SilverKeyLook third{};
    // A round five-way stick (a rocker shape round all over) in its own colour where it is set.
    SilverKeyLook stick{};
    // Closed: a panel of another colour round the cover screen and keys (the 9500's navy one), from
    // panelLeft to panelRight across the window and down to panelBottom, in strip units.
    Rgb panel{};
    float panelLeft{0}, panelRight{0}, panelBottom{0}, panelCorner{0};
    // A round stick's middle as a disc of its own colour, its radius a fraction of the stick's width; 0 for none.
    Rgb stickCentre{};
    float stickCentreRadius{0};
};
// A surface of its own colour under keys, like a keyboard's dark plate or the lighter shield
// round a cover screen: a rectangle in strip units with y from the screen's foot (negative beside
// the screen, so it reaches into the lid columns), its top and bottom corners rounded apart, and
// an optional rim round it.
// A topCorner below 0 makes the well the ellipse filling r.
struct CommunicatorWell {
    SDL_Rect r;
    float topCorner, bottomCorner;
    Rgb colour;
    float rim{0};
    Rgb rimColour{};
};
struct CommunicatorArt {
    const CommunicatorLook* look;
    const ClamLegend* legends;
    size_t count;
    bool (*second)(size_t);
    bool closed;
    bool (*third)(size_t){nullptr};
    const CommunicatorWell* wells{nullptr};
    size_t wellCount{0};
    // A key's outline as a signed distance (index, bounds, corner, x, y in strip units), for curved keys
    // and keys that follow the housing; nullptr for rounded rectangles.
    float (*keyDistance)(size_t,const SDL_Rect&,float,float,float){nullptr};
};
// Draws an art's wells, moved down by dy (the lid columns' rows, so y 0 is the screen's foot).
// Signed distance, near enough for edges, to the ellipse filling r.
float ellipseDistance(const SDL_Rect& r, float x, float y) {
    const float a=r.w*0.5f,b=r.h*0.5f,u=(x-r.x-a)/a,v=(y-r.y-b)/b,f=std::hypot(u,v);
    const float gx=u/a,gy=v/b,g=std::hypot(gx,gy);
    return g>1e-6f ? (f*f-1)/(2*g*std::max(f,1e-3f))*1.f : -std::min(a,b);
}
void paintCommunicatorWells(Canvas& canvas, const CommunicatorArt& art, float dy) {
    for(size_t i=0;i<art.wellCount;++i) {
        const auto& w=art.wells[i];
        SDL_Rect r=w.r;r.y+=int(dy);
        auto d=[&](float x,float y) {
            if(w.topCorner<0)return ellipseDistance(r,x,y);
            return deviceRoundedDistance(r,y<r.y+r.h*0.5f ? w.topCorner : w.bottomCorner,x,y);
        };
        const float m=w.rim+2;
        if(w.rim>0)canvas.paint(r.x-m,r.y-m,r.x+r.w+m,r.y+r.h+m,[&](float x,float y) {return canvas.edge(d(x,y)-w.rim);},
                                [&](float x,float y,Rgb) {return w.rimColour+Rgb{2,2,2}*speckle(x,y);});
        canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+2,[&](float x,float y) {return canvas.edge(d(x,y));},
                     [&](float x,float y,Rgb) {return w.colour+Rgb{2,2,2}*speckle(x,y);});
    }
}
// The art for a Communicator style, nullptr for any other.
const CommunicatorArt* communicatorArt(DeviceControlStyle style);

void paintCommunicatorRockers(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                              const SilverKeyLook& keyLook, DeviceControlSection section,
                              const SilverKeyLook* stickLook=nullptr, Rgb centre={0,0,0}, float centreRadius=0) {
    for(size_t i=0;i<profile.count;++i) {
        const auto& first=profile.buttons[i];
        if(first.shape.w<=0 || first.section!=section)continue;
        // The first part of each shape draws the whole rocker.
        bool drawn=false;
        for(size_t j=0;j<i;++j)if(SDL_RectEquals(&profile.buttons[j].shape,&first.shape))drawn=true;
        if(drawn)continue;
        const SDL_Rect s=first.shape;
        const float corner=deviceButtonCorner(profile,first);
        // A stick: a round knob with a dimple and no arrows.
        const bool stick=corner*2>=std::min(s.w,s.h)-1;
        // A ring: a square five-way in the stick's colour round a dark square middle, no arrows.
        const bool ring=!stick && centreRadius>0;
        const SilverKeyLook& look=(stick || ring) && stickLook ? *stickLook : keyLook;
        canvas.paint(s.x-2,s.y,s.x+s.w+3,s.y+s.h+4,[&](float x,float y) {
            return clamp01(0.5f-deviceRoundedDistance(s,corner,x-0.8f,y-1.8f)/2.2f)*0.55f;
        },[](float,float,Rgb) {return Rgb{6,6,8};});
        paintSilverKey(canvas,s,corner,false,DeviceControlIcon::legend,1,look,false);
        if(stick && centreRadius>0) {
            const float cx=s.x+s.w*0.5f,cy=s.y+s.h*0.5f,rr=std::min(s.w,s.h)*centreRadius;
            canvas.paint(cx-rr-2,cy-rr-2,cx+rr+2,cy+rr+2,[&](float x,float y) {
                return canvas.edge(std::hypot(x-cx,y-cy)-rr);
            },[&](float x,float y,Rgb) {return centre*(1.25f-0.5f*clamp01((y-cy+rr)/(2*rr)))+Rgb{2,2,2}*speckle(x,y);});
        } else if(ring) {
            const float half=std::min(s.w,s.h)*centreRadius;
            const SDL_Rect m{int(s.x+s.w*0.5f-half),int(s.y+s.h*0.5f-half),int(2*half),int(2*half)};
            canvas.paint(m.x-2,m.y-2,m.x+m.w+2,m.y+m.h+2,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(m,half*0.3f,x,y));
            },[&](float x,float y,Rgb) {return centre+Rgb{2,2,2}*speckle(x,y);});
        } else if(stick) {
            const float cx=s.x+s.w*0.5f,cy=s.y+s.h*0.5f,rr=std::min(s.w,s.h)*0.2f;
            canvas.paint(cx-rr-2,cy-rr-2,cx+rr+2,cy+rr+2,[&](float x,float y) {
                return canvas.edge(std::fabs(std::hypot(x-cx,y-cy)-rr)-0.6f)*0.5f;
            },[&](float,float,Rgb) {return look.groove;});
        }
        for(size_t j=i;j<profile.count;++j) {
            const auto& b=profile.buttons[j];
            if(!SDL_RectEquals(&b.shape,&s))continue;
            const SDL_Rect& r=b.bounds;
            const bool held=(pressed&deviceKeyBit(b.key))!=0;
            if(held)canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(s,corner,x,y))*0.45f;
            },[](float,float,Rgb) {return Rgb{0,0,0};});
            if(stick || ring)continue;
            // An arrow pointing away from the rocker's middle.
            const float kx=r.x+r.w*0.5f,ky=r.y+r.h*0.5f+(held ? 0.7f : 0);
            float dx=kx-(s.x+s.w*0.5f),dy=ky-(s.y+s.h*0.5f);
            // The middle part (a five-way's select) has no arrow.
            if(std::fabs(dx)<2 && std::fabs(dy)<2)continue;
            if(std::fabs(dx)*s.h>std::fabs(dy)*s.w)dx=dx>0 ? 1.f : -1.f,dy=0;else dy=dy>0 ? 1.f : -1.f,dx=0;
            const float a=std::min(r.w,r.h)*0.22f;
            const std::array<std::array<float,2>,3> tri{{{dx*a,dy*a},{-dx*a*0.6f-dy*a,-dy*a*0.6f+dx*a},
                                                         {-dx*a*0.6f+dy*a,-dy*a*0.6f-dx*a}}};
            const Rgb ink=held ? look.inkHeld : look.ink;
            canvas.paint(kx-a-2,ky-a-2,kx+a+2,ky+a+2,[&](float x,float y) {
                return canvas.edge(polygon(x-kx,y-ky,tri));
            },[&](float,float,Rgb) {return ink;});
        }
    }
}

void paintCommunicatorControls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed) {
    const auto& art=*communicatorArt(profile.style);
    const auto& look=*art.look;
    const float W=profile.width,H=profile.height;
    auto grain=[&](float x,float y) {return Rgb{2,2,2}*speckle(x,y);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{14,14,16};});
    if(art.closed) {
        // The front carries on from beside the cover screen, its lower corners rounded off.
        const int top=int(W*0.2f);
        const SDL_Rect face{0,-top,profile.width,profile.height+top};
        canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(face,W*0.09f,x,y));},
                     [&](float x,float y,Rgb) {return look.board.body+grain(x,y);});
        if(look.panelRight>look.panelLeft) {
            const float r=look.panelCorner;
            const SDL_Rect panel{int(look.panelLeft),-int(2*r),int(look.panelRight-look.panelLeft),int(look.panelBottom+2*r)};
            canvas.paint(look.panelLeft,0,look.panelRight,look.panelBottom,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(panel,r,x,y));
            },[&](float x,float y,Rgb) {return look.panel+grain(x,y);});
        }
    } else {
        canvas.paint(0,0,W,look.lidFoot,[](float,float) {return 1.f;},
                     [&](float x,float y,Rgb) {return look.board.body+grain(x,y);});
        // The hinge, shaded as a cylinder.
        const float t0=look.lidFoot,t1=look.hingeBottom;
        canvas.paint(0,t0,W,t1,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
            const float t=clamp01((y-t0)/(t1-t0));
            return look.hinge*(0.55f+0.6f*std::pow(std::sin(t*3.14159265f),0.7f))+grain(x,y);
        });
        const SDL_Rect deck{0,int(t1)-20,profile.width,int(H-t1)+20};
        canvas.paint(0,t1,W,H,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(deck,18,x,y));},
                     [&](float x,float y,Rgb) {
            // The front edge rolls under.
            return (look.board.deck+grain(x,y))*(1-0.35f*clamp01((y-(H-8))/7));
        });
        canvas.paint(0,t1,W,t1+5,[&](float,float y) {return clamp01((t1+5-y)/5)*0.5f;},
                     [](float,float,Rgb) {return Rgb{6,6,8};});
    }
    paintCommunicatorWells(canvas,art,0);
    paintClamKeys(canvas,profile,0,pressed,art.legends,art.count,look.board,&look.second,art.second,
                  DeviceControlSection::keyboard,art.third ? &look.third : nullptr,art.third,art.keyDistance);
    paintCommunicatorRockers(canvas,profile,pressed,art.closed ? look.second : look.board.key,
                             DeviceControlSection::keyboard,look.stick.grooveWidth>0 ? &look.stick : nullptr,
                             look.stickCentre,look.stickCentreRadius);
}

// A lid column from x0 to x1 (lid units) the screen's height: the lid or front colour and its keys.
void paintCommunicatorLid(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                          float x0, float x1, float rows) {
    const auto& art=*communicatorArt(profile.style);
    const auto& look=*art.look;
    canvas.paint(x0,0,x1,rows,[](float,float) {return 1.f;},
                 [&](float x,float y,Rgb) {return look.board.body+Rgb{2,2,2}*speckle(x,y);});
    const float p0=std::max(x0,look.panelLeft),p1=std::min(x1,look.panelRight);
    if(p1>p0)canvas.paint(p0,0,p1,rows,[](float,float) {return 1.f;},
                          [&](float x,float y,Rgb) {return look.panel+Rgb{2,2,2}*speckle(x,y);});
    paintCommunicatorWells(canvas,art,rows);
    ClamKeyboardLook lid=look.board;
    lid.key=look.lidKey;
    paintClamKeys(canvas,profile,0,pressed,art.legends,art.count,lid,nullptr,nullptr,DeviceControlSection::lid,
                  nullptr,nullptr);
    paintCommunicatorRockers(canvas,profile,pressed,look.lidKey,DeviceControlSection::lid);
}
void paintLidColumn(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                    float x0, float x1, float rows) {
    if(communicatorArt(profile.style))paintCommunicatorLid(canvas,profile,pressed,x0,x1,rows);
}
// Nokia 9000: dark warm grey body, blue-grey keys with dark print, black function keys with white print,
// navy application keys. Closed: charcoal front, dark grey keys with white print.
const ClamLegend nokia9000Legends[71]={
    {"Esc","",CM::label},{"Tel.","",CM::label},{"Fax","",CM::label},{"SMS","",CM::label},{"Internet","",CM::label},
    {"Contacts","",CM::label},{"Notes","",CM::label},{"Calendar","",CM::label},{"System","",CM::label},
    {"Extras","",CM::label},{"Help","",CM::label},
    {"1","!"},{"2","\""},{"3","£"},{"4","$"},{"5","%"},{"6","#"},{"7","&"},{"8","*"},{"9","("},{"0",")"},{"=","+"},
    {"","",CM::backspace},
    {"","",CM::tab},{"Q",""},{"W",""},{"E",""},{"R",""},{"T",""},{"Y",""},{"U",""},{"I",""},{"O",""},{"P",""},
    {"","",CM::enter},
    {"Caps","",CM::label},{"A",""},{"S",""},{"D",""},{"F",""},{"G",""},{"H",""},{"J",""},{"K",""},{"L",""},
    {"Shift","",CM::label},{"Z",""},{"X",""},{"C",""},{"V",""},{"B",""},{"N",""},{"M",""},{"-","'"},
    {"Ctrl","",CM::label},{"Chr","",CM::label},{"/","?"},{"",""},{",","<"},{".",">"},{":",";"},
    {"","",CM::up},{"","",CM::left},{"","",CM::right},{"","",CM::down},
    {"","",CM::up},{"","",CM::down},{"",""},{"",""},{"",""},{"",""}
};
const ClamLegend nokia9000PhoneLegends[20]={
    {"","",CM::bar,CI::fn},
    {"","",CM::up},
    {"","",CM::bar,CI::fn},
    {"C","",CM::label},
    {"","",CM::down},
    {"ABC","",CM::label},
    {"","",CM::icon,CI::lock,DeviceControlIcon::phone},
    {"","",CM::icon,CI::alt,DeviceControlIcon::phoneEnd},
    {"1","",CM::digit},
    {"2","abc",CM::digit},
    {"3","def",CM::digit},
    {"4","ghi",CM::digit},
    {"5","jkl",CM::digit},
    {"6","mno",CM::digit},
    {"7","pqrs",CM::digit},
    {"8","tuv",CM::digit},
    {"9","wxyz",CM::digit},
    {"*","+",CM::digit},
    {"0","",CM::digit},
    {"#","",CM::digit}
};
const CommunicatorLook nokia9000Look{
    ClamKeyboardLook{Rgb{76,73,70},Rgb{76,73,70},Rgb{76,73,70},
        SilverKeyLook{Rgb{22,22,24},Rgb{170,174,182},Rgb{148,152,160},Rgb{6,6,8},Rgb{96,96,100},Rgb{28,30,34},Rgb{26,28,32},
                      0.9f,0.72f,0.04f},
        Rgb{90,160,220},Rgb{90,160,220},Rgb{90,160,220},0.4f,true,1,1.3f},
    SilverKeyLook{Rgb{18,18,22},Rgb{40,82,150},Rgb{28,62,120},Rgb{6,6,8},Rgb{96,96,98},Rgb{232,236,244},Rgb{196,200,210},
                  0.9f,0.72f,0.06f},
    SilverKeyLook{Rgb{10,10,12},Rgb{38,38,40},Rgb{26,26,28},Rgb{6,6,8},Rgb{80,80,82},Rgb{220,222,224},Rgb{180,182,186},
                  0.9f,0.72f,0.1f},
    Rgb{70,67,64},5,15,
    SilverKeyLook{Rgb{10,10,12},Rgb{40,40,42},Rgb{28,28,30},Rgb{6,6,8},Rgb{80,80,82},Rgb{226,228,230},Rgb{186,188,192},
                  0.9f,0.72f,0.06f}};
const CommunicatorLook nokia9000ClosedLook{
    ClamKeyboardLook{Rgb{76,73,70},Rgb{76,73,70},Rgb{76,73,70},
        SilverKeyLook{Rgb{16,16,18},Rgb{84,86,88},Rgb{62,64,66},Rgb{4,4,6},Rgb{90,90,92},Rgb{226,228,230},Rgb{184,186,190},
                      1.0f,0.72f,0.06f},
        Rgb{80,190,226},Rgb{60,180,120},Rgb{214,56,48}},
    SilverKeyLook{Rgb{14,14,16},Rgb{84,86,90},Rgb{60,62,66},Rgb{4,4,6},Rgb{90,90,92},Rgb{226,228,230},Rgb{184,186,190},
                  1.0f,0.72f,0.06f},
    SilverKeyLook{},Rgb{0,0,0},0,0};
// The 9000's black keys: Esc, Help, Backspace, Tab, Enter, Caps, Shift, Ctrl, Chr and the arrows.
bool nokia9000Function(size_t i) {
    for(size_t f:{0,10,22,23,34,35,45,54,55})if(i==f)return true;
    return i>=61 && i<=64;
}
// Nokia 9300: a silver lid, deck and keys with dark grey print and blue Chr print. 9300i: the same
// silver lid over a charcoal base and black keys with white print. Closed: a gunmetal front, dark
// grey keys with white print, a silver five-way ring.
const ClamLegend nokia9300Legends[75]={
    {"Desk","",CM::label},{"Telephone","",CM::label},{"Messaging","",CM::label},{"Web","",CM::label},
    {"Contacts","",CM::label},{"Documents","",CM::label},{"Calendar","",CM::label},{"My own","",CM::label},
    {"Esc","",CM::label},{"1","!"},{"2","\""},{"3","#"},{"4","$"},{"5","%"},{"6","&"},{"7","/"},{"8","("},{"9",")"},
    {"0","="},{"+","?"},{"","",CM::backspace},
    {"","",CM::tab},{"Q",""},{"W",""},{"E",""},{"R",""},{"T",""},{"Y",""},{"U",""},
    {"I",""},{"O",""},{"P",""},{"@","*"},{"","",CM::enter},
    {"Caps","",CM::label},{"A",""},{"S",""},{"D",""},{"F",""},{"G",""},{"H",""},{"J",""},{"K",""},{"L",""},
    {"'","\""},{";",":"},
    {"","",CM::shift},{"Z",""},{"X",""},{"C",""},{"V",""},{"B",""},{"N",""},{"M",""},{"","",CM::up},{"-","_"},
    {"","",CM::shift},
    {"Ctrl","",CM::label},{"Chr","",CM::label,CI::fn},{",","<"},{".",">"},{"",""},
    {"","",CM::left},{"","",CM::down},{"","",CM::right},{"Menu","",CM::label},
    {"",""},{"",""},{"",""},{"",""},{"",""},
    {"",""},{"",""},{"",""},{"",""}
};
const ClamLegend nokia9300PhoneLegends[21]={
    {"","",CM::bar,CI::fn},
    {"","",CM::bar,CI::fn},
    {"","",CM::icon,CI::lock,DeviceControlIcon::phone},
    {"","",CM::icon,CI::alt,DeviceControlIcon::phoneEnd},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"1","",CM::digit},
    {"2","abc",CM::digit},
    {"3","def",CM::digit},
    {"4","ghi",CM::digit},
    {"5","jkl",CM::digit},
    {"6","mno",CM::digit},
    {"7","pqrs",CM::digit},
    {"8","tuv",CM::digit},
    {"9","wxyz",CM::digit},
    {"*","+",CM::digit},
    {"0","",CM::digit},
    {"#","",CM::digit}
};
// Flat keys set edge to edge in a plate, as on the 9300, 9500 and E90: no sheen, no lip, a fine groove.
SilverKeyLook tileKey(Rgb plate, Rgb face, Rgb ink) {
    return SilverKeyLook{plate,face*1.03f,face*0.97f,Rgb{0,0,0},plate,ink,ink*0.8f,0.6f,0.8f,0};
}
const SilverKeyLook nokia9300Silver=tileKey(Rgb{118,120,124},Rgb{204,206,209},Rgb{58,60,66});
const SilverKeyLook nokia9300Black=tileKey(Rgb{14,14,16},Rgb{40,40,42},Rgb{228,228,230});
const SilverKeyLook nokia9300Command=tileKey(Rgb{120,122,126},Rgb{188,190,194},Rgb{58,60,66});
const SilverKeyLook nokia9300Knob{Rgb{60,62,66},Rgb{214,216,220},Rgb{160,162,168},Rgb{20,20,24},Rgb{120,120,122},
                                  Rgb{40,40,44},Rgb{30,30,34},0.9f,0.72f,0.3f};
const SilverKeyLook nokia9300KnobDark{Rgb{20,20,22},Rgb{150,152,156},Rgb{96,98,102},Rgb{30,30,34},Rgb{60,60,62},
                                      Rgb{40,40,44},Rgb{30,30,34},0.9f,0.72f,0.3f};
const CommunicatorLook nokia9300Look{
    ClamKeyboardLook{Rgb{190,192,196},Rgb{182,184,188},Rgb{182,184,188},nokia9300Silver,
                     Rgb{40,110,200},Rgb{58,60,66},Rgb{40,110,200},0.12f,true,1.25f},
    nokia9300Silver,nokia9300Command,Rgb{170,172,176},5,15,SilverKeyLook{},nokia9300Knob};
const CommunicatorLook nokia9300iLook{
    ClamKeyboardLook{Rgb{190,192,196},Rgb{70,68,66},Rgb{70,68,66},nokia9300Black,
                     Rgb{90,180,230},Rgb{228,228,230},Rgb{90,180,230},0.12f,true,1.25f},
    nokia9300Black,nokia9300Command,Rgb{170,172,176},5,15,SilverKeyLook{},nokia9300KnobDark};
// The keyboard plate the 9300's keys sit in.
const CommunicatorWell nokia9300Plate[]={{{6,20,814,241},4,8,Rgb{118,120,124}}};
const CommunicatorWell nokia9300iPlate[]={{{6,20,814,241},4,8,Rgb{14,14,16}}};
const SilverKeyLook nokia9300FrontKey=tileKey(Rgb{40,38,36},Rgb{150,144,138},Rgb{240,240,240});
const CommunicatorLook nokia9300ClosedLook{
    ClamKeyboardLook{Rgb{128,123,118},Rgb{128,123,118},Rgb{128,123,118},nokia9300FrontKey,
        Rgb{60,150,230},Rgb{60,180,90},Rgb{214,60,70},0.1f,false,2.0f},
    nokia9300FrontKey,SilverKeyLook{},Rgb{0,0,0},0,0,SilverKeyLook{},nokia9300Knob,
    Rgb{},0,0,0,0,Rgb{22,22,24},0.22f};
// The 9300's keypad sits in a D-shaped well with a bright rim, its foot rounded.
// The 9300's keys stay 4 units in from the edge of the dark well, so the bottom row follows its curve.
float nokia9300FrontOutline(size_t, const SDL_Rect& r, float c, float x, float y) {
    const SDL_Rect w{6,8,376,442};
    return std::max(deviceRoundedDistance(r,c,x,y),deviceRoundedDistance(w,y<w.y+w.h*0.5f ? 12.f : 60.f,x,y)+4);
}
const CommunicatorWell nokia9300Front[]={{{6,8,376,442},12,60,Rgb{40,38,36},3,Rgb{206,204,200}}};
// Nokia 9500: a warm grey lid and base, black keys with white print and yellow-green Chr print, a
// black joystick, grey command keys. Closed: silver sides round a navy panel with navy keys, white
// print and a dark ring.
const ClamLegend nokia9500Legends[75]={
    {"Desk","",CM::label},
    {"Telephone","",CM::label},
    {"Messaging","",CM::label},
    {"Web","",CM::label},
    {"Contacts","",CM::label},
    {"Documents","",CM::label},
    {"Calendar","",CM::label},
    {"My own","",CM::label},
    {"Esc","",CM::label},
    {"1","!"},
    {"2","\""},
    {"3","#"},
    {"4","$"},
    {"5","%"},
    {"6","&"},
    {"7","/"},
    {"8","("},
    {"9",")"},
    {"0","="},
    {"+","*"},
    {"","",CM::backspace},
    {"","",CM::tab},
    {"Q",""},
    {"W",""},
    {"E",""},
    {"R",""},
    {"T",""},
    {"Y",""},
    {"U",""},
    {"I",""},
    {"O",""},
    {"P",""},
    {"#","~"},
    {"","",CM::enter},
    {"Caps","",CM::label},
    {"A",""},
    {"S",""},
    {"D",""},
    {"F",""},
    {"G",""},
    {"H",""},
    {"J",""},
    {"K",""},
    {"L",""},
    {";",":"},
    {"@","'"},
    {"","",CM::shift},
    {"Z",""},
    {"X",""},
    {"C",""},
    {"V",""},
    {"B",""},
    {"N",""},
    {"M",""},
    {"","",CM::up},
    {"/","?"},
    {"","",CM::shift},
    {"Ctrl","",CM::label},
    {"Chr","",CM::label,CI::fn},
    {",","<"},
    {".",">"},
        {"",""},
    {"","",CM::left},
    {"","",CM::down},
    {"","",CM::right},
    {"Menu","",CM::label},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""}
};
const ClamLegend nokia9500PhoneLegends[21]={
    {"","",CM::bar,CI::fn},
    {"","",CM::bar,CI::fn},
    {"","",CM::icon,CI::lock,DeviceControlIcon::phone},
    {"","",CM::icon,CI::alt,DeviceControlIcon::phoneEnd},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"1","",CM::digit},
    {"2","abc",CM::digit},
    {"3","def",CM::digit},
    {"4","ghi",CM::digit},
    {"5","jkl",CM::digit},
    {"6","mno",CM::digit},
    {"7","pqrs",CM::digit},
    {"8","tuv",CM::digit},
    {"9","wxyz",CM::digit},
    {"*","+",CM::digit},
    {"0","",CM::digit},
    {"#","",CM::digit}
};
const CommunicatorLook nokia9500Look{
    ClamKeyboardLook{Rgb{156,154,152},Rgb{150,148,146},Rgb{150,148,146},nokia9300Black,
                     Rgb{180,204,70},Rgb{228,228,230},Rgb{180,204,70},0.12f,true,1.25f},
    nokia9300Black,
    tileKey(Rgb{80,80,82},Rgb{160,158,156},Rgb{40,40,44}),
    Rgb{140,138,136},5,15,SilverKeyLook{},
    SilverKeyLook{Rgb{8,8,10},Rgb{70,70,72},Rgb{30,30,32},Rgb{4,4,6},Rgb{60,60,62},Rgb{200,200,204},Rgb{170,170,174},
                  0.9f,0.72f,0.3f}};
const SilverKeyLook nokia9500FrontKey=tileKey(Rgb{14,16,26},Rgb{46,54,74},Rgb{232,234,240});
const CommunicatorLook nokia9500ClosedLook{
    ClamKeyboardLook{Rgb{170,172,176},Rgb{170,172,176},Rgb{170,172,176},nokia9500FrontKey,
        Rgb{70,170,230},Rgb{60,180,90},Rgb{214,56,48},0.1f,false,1.5f},
    nokia9500FrontKey,SilverKeyLook{},Rgb{0,0,0},0,0,SilverKeyLook{},nokia9300Knob,
    Rgb{40,46,62},6,346,392,30,Rgb{16,16,20},0.24f};
// The 9500's keys sit in a black plate, its command keys in a dark frame.
// The 9500's front keys stay 8 units in from the navy panel's edge, following its rounded foot.
float nokia9500FrontOutline(size_t, const SDL_Rect& r, float c, float x, float y) {
    const SDL_Rect panel{6,-60,340,452};
    return std::max(deviceRoundedDistance(r,c,x,y),deviceRoundedDistance(panel,30,x,y)+8);
}
const CommunicatorWell nokia9500Plate[]={{{33,20,742,236},4,8,Rgb{14,14,16}},{{728,-200,76,178},4,4,Rgb{80,80,82}}};
// Nokia E90: a dark brown body, dark grey-brown keys with white print and blue Chr print, green
// Call and red End, blue soft key bars. Closed: the brown body round a grey-brown inner panel, dark
// grey keys with white print and a silver ring round the five-way.
const ClamLegend nokiaE90Legends[74]={
    {"Desk","",CM::label},
    {"Contacts","",CM::label},
    {"Messaging","",CM::label},
    {"Web","",CM::label},
    {"Notes","",CM::label},
    {"Calendar","",CM::label},
    {"My own","",CM::label},
    {"","",CM::icon,CI::plain,DeviceControlIcon::menu},
    {"","",CM::sunUp},
    {"1","!"},
    {"2","\""},
    {"3","£"},
    {"4","$"},
    {"5","%"},
    {"6","^"},
    {"7","&"},
    {"8","*"},
    {"9","("},
    {"0",")"},
    {"","",CM::icon,CI::plain,DeviceControlIcon::home},
    {"Q",""},
    {"W",""},
    {"E",""},
    {"R",""},
    {"T",""},
    {"Y",""},
    {"U",""},
    {"I",""},
    {"O",""},
    {"P",""},
    {"","",CM::tab},
    {"A",""},
    {"S",""},
    {"D",""},
    {"F",""},
    {"G",""},
    {"H",""},
    {"J",""},
    {"K",""},
    {"L",""},
    {";",":"},
    {"'","@"},
    {"","",CM::backspace},
    {"","",CM::shift},
    {"Z",""},
    {"X",""},
    {"C",""},
    {"V",""},
    {"B",""},
    {"N",""},
    {"M",""},
    {",","<"},
    {".",">"},
    {"/","?"},
    {"","",CM::shift},
    {"","",CM::enter},
    {"Ctrl","",CM::label},
    {"Chr","",CM::label,CI::fn},
    {"\\","|"},
    {"[","]"},
    {"",""},
    {"-","_"},
    {"+","="},
    {"#","~"},
    {"Chr","",CM::label,CI::fn},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"","tl",CM::corner,CI::lock},
    {"","bl",CM::corner,CI::alt},
    {"","tr",CM::corner,CI::fn},
    {"","br",CM::corner,CI::fn}
};
const ClamLegend nokiaE90PhoneLegends[23]={
    {"","tl",CM::corner,CI::fn},
    {"","",CM::icon,CI::plain,DeviceControlIcon::menu},
    {"","bl",CM::corner,CI::lock},
    {"","tr",CM::corner,CI::fn},
    {"C","",CM::label},
    {"","br",CM::corner,CI::alt},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"1","",CM::digit},
    {"2","abc",CM::digit},
    {"3","def",CM::digit},
    {"4","ghi",CM::digit},
    {"5","jkl",CM::digit},
    {"6","mno",CM::digit},
    {"7","pqrs",CM::digit},
    {"8","tuv",CM::digit},
    {"9","wxyz",CM::digit},
    {"*","+",CM::digit},
    {"0","",CM::digit},
    {"#","",CM::digit}
};
const SilverKeyLook nokiaE90Key=tileKey(Rgb{40,34,30},Rgb{74,67,63},Rgb{232,230,228});
const SilverKeyLook nokiaE90LidKey=tileKey(Rgb{20,18,17},Rgb{48,44,42},Rgb{232,230,228});
const SilverKeyLook nokiaE90Ring{Rgb{60,56,54},Rgb{196,188,182},Rgb{160,152,146},Rgb{20,20,24},Rgb{120,116,112},
                                 Rgb{40,40,44},Rgb{30,30,34},0.9f,0.72f,0.1f};
const CommunicatorLook nokiaE90Look{
    ClamKeyboardLook{Rgb{83,71,63},Rgb{80,69,61},Rgb{80,69,61},nokiaE90Key,
                     Rgb{80,170,230},Rgb{70,190,90},Rgb{220,60,50},0.1f,true,1.8f},
    nokiaE90Key,nokiaE90LidKey,Rgb{50,44,40},5,15,SilverKeyLook{},nokiaE90Ring,
    Rgb{0,0,0},0,0,0,0,Rgb{70,63,58},0.3f};
// The E90's keys sit in a dark plate, the application keys on a band of it.
const CommunicatorWell nokiaE90Plate[]={{{85,16,895,50},4,4,Rgb{40,34,30}},{{7,66,1048,350},4,10,Rgb{40,34,30}},
                                         {{860,70,192,135},3,3,Rgb{70,63,59}}};
const CommunicatorLook nokiaE90ClosedLook{
    ClamKeyboardLook{Rgb{83,71,63},Rgb{83,71,63},Rgb{83,71,63},nokiaE90Key,
                     Rgb{80,170,230},Rgb{70,190,90},Rgb{220,60,50},0.1f,false,1.4f},
    nokiaE90Key,SilverKeyLook{},Rgb{0,0,0},0,0,SilverKeyLook{},nokiaE90Ring,
    Rgb{58,51,46},6,326,346,18,Rgb{70,63,58},0.3f};
const CommunicatorWell nokiaE90Front[]={{{15,27,302,317},4,10,Rgb{40,34,30}}};
// The E90's front keys stay 3 units in from the plate's edge.
float nokiaE90FrontOutline(size_t, const SDL_Rect& r, float c, float x, float y) {
    const SDL_Rect w{15,27,302,317};
    return std::max(deviceRoundedDistance(r,c,x,y),deviceRoundedDistance(w,y<w.y+w.h*0.5f ? 4.f : 10.f,x,y)+3);
}
// Nokia 9210: warm silver lid, hinge and deck, dark grey keys with white print and green Chr
// print, small slate application keys, dark grey command keys. Closed: a silver front, dark
// keypad keys with white print, light cluster keys with dark print.
const ClamLegend nokia9210Legends[68]={
    {"Desk","",CM::label},
    {"Tel","",CM::label},
    {"Messaging","",CM::label},
    {"Internet","",CM::label},
    {"Contacts","",CM::label},
    {"Calendar","",CM::label},
    {"Office","",CM::label},
    {"Extras","",CM::label},
    {"Esc","",CM::label},
    {"1","!"},
    {"2","\""},
    {"3","#"},
    {"4","$"},
    {"5","%"},
    {"6","&"},
    {"7","/"},
    {"8","("},
    {"9",")"},
    {"0","?"},
    {"","",CM::backspace},
    {"Tab","",CM::label},
    {"Q",""},
    {"W",""},
    {"E",""},
    {"R",""},
    {"T",""},
    {"Y",""},
    {"U",""},
    {"I",""},
    {"O",""},
    {"P",""},
    {"","",CM::enter},
    {"Caps","",CM::label},
    {"A",""},
    {"S",""},
    {"D",""},
    {"F",""},
    {"G",""},
    {"H",""},
    {"J",""},
    {"K",""},
    {"L",""},
    {"'","@"},
    {"Shift","",CM::shift},
    {"Z",""},
    {"X",""},
    {"C",""},
    {"V",""},
    {"B",""},
    {"N",""},
    {"M",""},
    {",",";"},
    {".",":"},
    {"Ctrl","",CM::label},
    {"Chr","",CM::label,CI::fn},
    {"-","_"},
    {"/","\\"},
    {"+","*"},
    {"",""},
    {"Menu","",CM::label},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""},
    {"",""}
};
const ClamLegend nokia9210PhoneLegends[20]={
    {"","",CM::bar,CI::fn},
    {"","",CM::chevronUp},
    {"","",CM::bar,CI::fn},
    {"","",CM::handset,CI::lock},
    {"","",CM::chevronDown},
    {"","",CM::handsetDown,CI::alt},
    {"","",CM::nokiaMenu},
    {"","",CM::powerRing},
    {"1","\x01",CM::phoneDigit},
    {"2","abc",CM::phoneDigit},
    {"3","def",CM::phoneDigit},
    {"4","ghi",CM::phoneDigit},
    {"5","jkl",CM::phoneDigit},
    {"6","mno",CM::phoneDigit},
    {"7","pqrs",CM::phoneDigit},
    {"8","tuv",CM::phoneDigit},
    {"9","wxyz",CM::phoneDigit},
    {"*","+",CM::phoneDigit},
    {"0","\x02",CM::phoneDigit},
    {"#","\x03",CM::phoneDigit}
};
// The 9110's: the letters small and raised, no marks on 0 and #.
const ClamLegend nokia9110PhoneLegends[20]={
    {"","",CM::bar,CI::fn},
    {"","",CM::chevronUp},
    {"","",CM::bar,CI::fn},
    {"","",CM::handset,CI::lock},
    {"","",CM::chevronDown},
    {"","",CM::handsetDown,CI::alt},
    {"","",CM::nokiaMenu},
    {"","",CM::powerRing},
    {"1","\x01",CM::phoneDigitRaised},
    {"2","abc",CM::phoneDigitRaised},
    {"3","def",CM::phoneDigitRaised},
    {"4","ghi",CM::phoneDigitRaised},
    {"5","jkl",CM::phoneDigitRaised},
    {"6","mno",CM::phoneDigitRaised},
    {"7","pqrs",CM::phoneDigitRaised},
    {"8","tuv",CM::phoneDigitRaised},
    {"9","wxyz",CM::phoneDigitRaised},
    {"*","+",CM::phoneDigitRaised},
    {"0","",CM::phoneDigitRaised},
    {"#","",CM::phoneDigitRaised}
};
const CommunicatorLook nokia9210Look{
    ClamKeyboardLook{Rgb{186,182,170},Rgb{178,174,162},Rgb{178,174,162},
        SilverKeyLook{Rgb{40,40,42},Rgb{92,95,98},Rgb{70,72,76},Rgb{8,8,10},Rgb{150,146,136},Rgb{238,238,240},Rgb{196,196,200},
                      0.9f,0.72f,0.08f},
        Rgb{120,196,70},Rgb{120,196,70},Rgb{120,196,70},0.55f,false,1,1.3f},
    SilverKeyLook{Rgb{40,40,44},Rgb{76,80,96},Rgb{58,62,78},Rgb{8,8,10},Rgb{150,146,136},Rgb{230,232,238},Rgb{190,192,198},
                  0.9f,0.72f,0.08f},
    tileKey(Rgb{14,14,16},Rgb{44,44,46},Rgb{230,230,232}),
    Rgb{170,166,154},5,14};
// The 9210's command keys sit in a black strip beside the screen.
const CommunicatorWell nokia9210Strip[]={{{707,-200,58,200},4,4,Rgb{14,14,16}}};
const CommunicatorLook nokia9210ClosedLook{
    ClamKeyboardLook{Rgb{164,162,156},Rgb{164,162,156},Rgb{164,162,156},
        SilverKeyLook{Rgb{30,30,32},Rgb{74,76,80},Rgb{58,60,64},Rgb{8,8,10},Rgb{186,184,178},Rgb{238,238,240},Rgb{196,196,200},
                      1.0f,0.72f,0.1f},
        Rgb{70,190,226},Rgb{60,180,80},Rgb{214,56,48}},
    SilverKeyLook{Rgb{110,112,116},Rgb{214,216,218},Rgb{190,192,196},Rgb{8,8,10},Rgb{226,228,230},Rgb{60,62,66},Rgb{50,52,56},
                  0.8f,0.75f,0.04f},
    SilverKeyLook{},Rgb{0,0,0},0,0};
// The 9210's and 9110's fan of keys under the cover screen, on a lighter shield round it.
// The oval face round the cover screen and the soft keys, scroll keys, Call and End.
const SDL_Rect nokia9210Oval{1,-188,250,302};
const CommunicatorWell nokia9210Shield[]={{nokia9210Oval,-1,-1,Rgb{196,198,200}}};
// The 9110's black oval has a taupe face under the screen, round its dark keys.
const CommunicatorWell nokia9110Shield[]={{nokia9210Oval,-1,-1,Rgb{30,30,32}},{{9,-40,234,148},-1,-1,Rgb{106,100,96}}};
bool nokia9210Front(size_t i) {return i<8;}
// The 9210's and 9110's front keys: the cluster's keys follow the oval 3 units in from its edge, Up
// bows down, Down is a V with Call and End as wedges either side of it, the two small keys round,
// and the keypad's keys are lenses on rows that curve up at the ends.
float nokia9210FrontOutline(size_t i, const SDL_Rect& r, float c, float x, float y) {
    const float inOval=ellipseDistance(nokia9210Oval,x,y)+3,mid=nokia9210Oval.x+nokia9210Oval.w*0.5f;
    const SDL_Rect down{100,44,52,56};
    switch(i) {
        case 0: case 2: return std::max(deviceRoundedDistance(r,10,x,y),inOval);
        case 1: {
            const SDL_Rect bow{r.x-8,r.y-r.h,r.w+16,2*r.h};
            return std::max(deviceRoundedDistance(r,6,x,y),ellipseDistance(bow,x,y));
        }
        case 4: {
            const std::array<std::array<float,2>,3> v{{{float(down.x),float(down.y)},{float(down.x+down.w),float(down.y)},
                                                       {mid,float(down.y+down.h)}}};
            // The triangle pulled in by 4 about its incentre, then rounded out by 4, so the V stays in its rectangle.
            static const auto inner=[&] {
                const auto& p0=v[0];const auto& p1=v[1];const auto& p2=v[2];
                const float la=std::hypot(p1[0]-p2[0],p1[1]-p2[1]),lb=std::hypot(p0[0]-p2[0],p0[1]-p2[1]),lc=std::hypot(p0[0]-p1[0],p0[1]-p1[1]);
                const float per=la+lb+lc,area=0.5f*std::fabs((p1[0]-p0[0])*(p2[1]-p0[1])-(p2[0]-p0[0])*(p1[1]-p0[1]));
                const float ix=(la*p0[0]+lb*p1[0]+lc*p2[0])/per,iy=(la*p0[1]+lb*p1[1]+lc*p2[1])/per,k=1-4.f*per*0.5f/area;
                auto q=v;
                for(auto& p:q)p={ix+(p[0]-ix)*k,iy+(p[1]-iy)*k};
                return q;
            }();
            return polygon(x,y,inner)-4;
        }
        case 3: case 5: {
            // The V's side, moved out by the gap between keys.
            const float sx=i==3 ? 1.f : -1.f,ax=i==3 ? down.x : down.x+down.w;
            const float dx=mid-ax,dy=float(down.h),n=std::hypot(dx,dy);
            const float side=((x-ax)*dy*sx-(y-down.y)*dx*sx)/n+4;
            return std::max({deviceRoundedDistance(r,10,x,y),inOval,side});
        }
        case 6: case 7: return std::hypot(x-r.x-r.w*0.5f,y-r.y-r.h*0.5f)-std::min(r.w,r.h)*0.5f;
        default: {
            const int col=int(i-8)%3;
            static const float cosT[3]={std::cos(0.1f),std::cos(0.f),std::cos(-0.1f)};
            static const float sinT[3]={std::sin(0.1f),std::sin(0.f),std::sin(-0.1f)};
            const float ct=cosT[col],st=sinT[col];
            const float dx=x-r.x-r.w*0.5f,dy=y-r.y-r.h*0.5f-(col==1 ? 2.f : -2.f);
            const float u=dx*ct+dy*st,v=-dx*st+dy*ct;
            const float a=r.w*0.42f,h=r.h*0.4f,R=(a*a+h*h)/(2*h);
            return std::max(std::hypot(u,v-(R-h))-R,std::hypot(u,v+(R-h))-R);
        }
    }
    (void)c;
}
bool nokia9210Cluster(size_t i) {return i<8;}
// Nokia 9110: charcoal lid and deck, taupe lozenge keys with light grey print and yellow Chr print,
// black function keys, slate blue application keys. Closed: charcoal front, dark keys, light print.
const ClamLegend nokia9110Legends[71]={
    {"Tel","",CM::label},
    {"Fax","",CM::label},
    {"SMS","",CM::label},
    {"Internet","",CM::label},
    {"Contacts","",CM::label},
    {"Notes","",CM::label},
    {"Calendar","",CM::label},
    {"System","",CM::label},
    {"?","",CM::label},
    {"1","!"},
    {"2","\""},
    {"3","\xa3"},
    {"4","$"},
    {"5","&"},
    {"6","#"},
    {"7","%"},
    {"8","*"},
    {"9","("},
    {"0",")"},
    {"","",CM::backspace},
    {"Tab","",CM::label},
    {"Q",""},
    {"W",""},
    {"E",""},
    {"R",""},
    {"T",""},
    {"Y",""},
    {"U",""},
    {"I",""},
    {"O",""},
    {"P",""},
    {"+","="},
    {"Caps","",CM::label},
    {"A",""},
    {"S",""},
    {"D",""},
    {"F",""},
    {"G",""},
    {"H",""},
    {"J",""},
    {"K",""},
    {"L",""},
    {";",":"},
    {"","",CM::enter},
    {"Chr","",CM::label,CI::fn},
    {"Z",""},
    {"X",""},
    {"C",""},
    {"V",""},
    {"B",""},
    {"N",""},
    {"M",""},
    {",","@"},
    {".","\\"},
    {"Ctrl","",CM::label},
    {"Shift","",CM::shift},
    {"'","<"},
    {"/",">"},
    {"",""},
    {"Shift","",CM::shift},
    {"","",CM::up},
    {"","",CM::left},
    {"","",CM::right},
    {"","",CM::down},
    {"","",CM::icon,CI::plain,DeviceControlIcon::menu},
    {"+",""},
    {"","",CM::sunUp},
    {"",""},
    {"",""},
    {"",""},
    {"",""}
};
const CommunicatorLook nokia9110Look{
    ClamKeyboardLook{Rgb{56,55,56},Rgb{54,53,54},Rgb{54,53,54},
        SilverKeyLook{Rgb{18,18,20},Rgb{104,99,93},Rgb{84,80,75},Rgb{4,4,6},Rgb{88,90,92},Rgb{214,216,218},Rgb{170,172,176},
                      0.9f,0.72f,0.1f},
        Rgb{214,200,90},Rgb{120,196,110},Rgb{120,196,110},0.55f,true,1,1.3f},
    SilverKeyLook{Rgb{16,18,20},Rgb{66,80,98},Rgb{50,62,80},Rgb{4,4,6},Rgb{88,90,92},Rgb{222,230,232},Rgb{180,190,192},
                  0.9f,0.72f,0.1f},
    SilverKeyLook{Rgb{12,12,14},Rgb{46,46,48},Rgb{34,34,36},Rgb{4,4,6},Rgb{88,90,92},Rgb{214,216,218},Rgb{170,172,176},
                  0.9f,0.72f,0.1f},
    Rgb{50,49,50},5,15};
const CommunicatorLook nokia9110ClosedLook{
    ClamKeyboardLook{Rgb{80,78,80},Rgb{80,78,80},Rgb{80,78,80},
        SilverKeyLook{Rgb{16,16,18},Rgb{52,52,54},Rgb{40,40,42},Rgb{4,4,6},Rgb{90,92,94},Rgb{226,228,230},Rgb{180,182,186},
                      1.2f,0.72f,0.08f},
        Rgb{70,170,226},Rgb{60,180,80},Rgb{214,56,48}},
    SilverKeyLook{Rgb{4,4,6},Rgb{60,60,62},Rgb{42,42,44},Rgb{4,4,6},Rgb{118,112,106},Rgb{230,232,234},Rgb{186,188,192},
                  1.0f,0.72f,0.08f},
    SilverKeyLook{},Rgb{0,0,0},0,0};
// Each Communicator's look and legends go above here.
const CommunicatorArt* communicatorArt(DeviceControlStyle style) {
    switch(style) {
        case DeviceControlStyle::nokia9110: {
            static const CommunicatorArt art{&nokia9110Look,nokia9110Legends,std::size(nokia9110Legends),
                                             [](size_t i) {return i>=1 && i<9;},false};
            return &art;
        }
        case DeviceControlStyle::nokia9110Closed: {
            static const CommunicatorArt art{&nokia9110ClosedLook,nokia9110PhoneLegends,std::size(nokia9110PhoneLegends),
                                             nokia9210Front,true,nullptr,nokia9110Shield,2,nokia9210FrontOutline};
            return &art;
        }
        case DeviceControlStyle::nokia9210: {
            static const CommunicatorArt art{&nokia9210Look,nokia9210Legends,std::size(nokia9210Legends),
                                             [](size_t i) {return i<8;},false,nullptr,nokia9210Strip,1};
            return &art;
        }
        case DeviceControlStyle::nokia9210Closed: {
            static const CommunicatorArt art{&nokia9210ClosedLook,nokia9210PhoneLegends,std::size(nokia9210PhoneLegends),
                                             nokia9210Front,true,nullptr,nokia9210Shield,1,nokia9210FrontOutline};
            return &art;
        }
        case DeviceControlStyle::nokiaE90: {
            static const CommunicatorArt art{&nokiaE90Look,nokiaE90Legends,std::size(nokiaE90Legends),
                                             [](size_t) {return false;},false,nullptr,nokiaE90Plate,3};
            return &art;
        }
        case DeviceControlStyle::nokiaE90Closed: {
            static const CommunicatorArt art{&nokiaE90ClosedLook,nokiaE90PhoneLegends,std::size(nokiaE90PhoneLegends),
                                             [](size_t) {return false;},true,nullptr,nokiaE90Front,1,nokiaE90FrontOutline};
            return &art;
        }
        case DeviceControlStyle::nokia9500: {
            static const CommunicatorArt art{&nokia9500Look,nokia9500Legends,std::size(nokia9500Legends),
                                             [](size_t) {return false;},false,nullptr,nokia9500Plate,2};
            return &art;
        }
        case DeviceControlStyle::nokia9500Closed: {
            static const CommunicatorArt art{&nokia9500ClosedLook,nokia9500PhoneLegends,std::size(nokia9500PhoneLegends),
                                             [](size_t) {return false;},true,nullptr,nullptr,0,nokia9500FrontOutline};
            return &art;
        }
        case DeviceControlStyle::nokia9300: case DeviceControlStyle::nokia9300i: {
            static const CommunicatorArt silver{&nokia9300Look,nokia9300Legends,std::size(nokia9300Legends),
                                                [](size_t) {return false;},false,nullptr,nokia9300Plate,1};
            static const CommunicatorArt charcoal{&nokia9300iLook,nokia9300Legends,std::size(nokia9300Legends),
                                                  [](size_t) {return false;},false,nullptr,nokia9300iPlate,1};
            return style==DeviceControlStyle::nokia9300 ? &silver : &charcoal;
        }
        case DeviceControlStyle::nokia9300Closed: {
            static const CommunicatorArt art{&nokia9300ClosedLook,nokia9300PhoneLegends,std::size(nokia9300PhoneLegends),
                                             [](size_t) {return false;},true,nullptr,nokia9300Front,1,nokia9300FrontOutline};
            return &art;
        }
        case DeviceControlStyle::nokia9000: {
            static const CommunicatorArt art{&nokia9000Look,nokia9000Legends,std::size(nokia9000Legends),
                                             [](size_t i) {return i>=1 && i<10;},false,nokia9000Function};
            return &art;
        }
        case DeviceControlStyle::nokia9000Closed: {
            static const CommunicatorArt art{&nokia9000ClosedLook,nokia9000PhoneLegends,std::size(nokia9000PhoneLegends),
                                             nokia9210Cluster,true};
            return &art;
        }
        default: return nullptr;
    }
}

// Casio E-55, EM-500 and E-700: one body colour to rounded lower corners. The four-way control is
// a disc in a bright ring with a small round Select in its middle, the held quarter darker; the
// program keys sit in bright rings, the lower two on a joined plate.
struct CasioPalmLook { Rgb body, ring, disc, centre, key, ink; };
void paintCasioPalmControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                            const CasioPalmLook& look) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    paintChinBody(canvas,W,H,ox-2.f,ox+profile.width+2.f,float(casioPalmChinBottom),24,22,look.body,look.body,3);
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.5f)*0.85f;},[](float,float,Rgb) {return Rgb{30,30,34};});
    auto shadow=[&](float cx,float cy,float R) {
        canvas.paint(cx-R-8,cy-R-8,cx+R+8,cy+R+10,[&](float x,float y) {
            return clamp01((3-(std::hypot(x-cx,y-cy-2)-R))/6)*0.45f;
        },[](float,float,Rgb) {return Rgb{8,8,10};});
    };
    // A bright ring, lit from above.
    auto ring=[&](float cx,float cy,float R) {
        canvas.paint(cx-R-1,cy-R-1,cx+R+1,cy+R+1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-R);},
                     [&](float,float y,Rgb) {return look.ring*(1.12f-0.3f*clamp01((y-cy+R)/(2*R)));});
    };
    auto face=[&](float cx,float cy,float R,Rgb c,bool held) {
        canvas.paint(cx-R-1,cy-R-1,cx+R+1,cy+R+1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-R);},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-cy+R)/(2*R)),r=std::hypot(x-cx,y-cy-R*0.2f)/R;
            const Rgb f=c*(1.08f-0.16f*t)*(1+0.1f*clamp01(1-r));
            return held ? f*0.62f : f;
        });
    };
    // The plate joining the lower program keys.
    const SDL_Rect* lower[2]={nullptr,nullptr};
    for(size_t i=0;i<profile.count;++i) {
        if(profile.buttons[i].key==keyIdHard2)lower[0]=&profile.buttons[i].bounds;
        if(profile.buttons[i].key==keyIdHard3)lower[1]=&profile.buttons[i].bounds;
    }
    if(lower[0] && lower[1]) {
        const float ax=ox+lower[0]->x+lower[0]->w*0.5f,ay=lower[0]->y+lower[0]->h*0.5f;
        const float bx=ox+lower[1]->x+lower[1]->w*0.5f,by=lower[1]->y+lower[1]->h*0.5f;
        canvas.paint(ax-40,by-40,bx+40,ay+42,[&](float x,float y) {return clamp01((3-(segment(x,y-2,ax,ay,bx,by)-16))/6)*0.45f;},
                     [](float,float,Rgb) {return Rgb{8,8,10};});
        canvas.paint(ax-40,by-40,bx+40,ay+40,[&](float x,float y) {return canvas.edge(segment(x,y,ax,ay,bx,by)-15);},
                     [&](float,float y,Rgb) {return look.ring*(1.1f-0.25f*clamp01((y-by+15)/(ay-by+30)));});
    }
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f,R=r.w*0.5f;
        const bool held=down(b.key);
        if(b.key==keyIdPower) {
            shadow(cx,cy,R-3);ring(cx,cy,R-2);face(cx,cy,R-5,look.ring*0.8f,held);
            continue;
        }
        shadow(cx,cy,R);ring(cx,cy,R);face(cx,cy,R-5,look.key,held);
        const float k=1.25f;
        canvas.paint(cx-14,cy-14,cx+14,cy+14,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-cx)/k,(y-cy-(held ? 0.7f : 0))/k)*k-0.8f)*0.85f;
        },[&](float,float,Rgb) {return look.ink;});
    }
    // The four-way control and Select.
    SDL_Rect n=profile.navigator;n.x+=ox;
    const float cx=n.x+n.w*0.5f,cy=n.y+n.h*0.5f,R=n.w*0.5f;
    shadow(cx,cy,R);ring(cx,cy,R);
    const float D=R*0.72f;
    canvas.paint(cx-D-1,cy-D-1,cx+D+1,cy+D+1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-D);},
                 [&](float x,float y,Rgb) {
        const float dx=x-cx,dy=y-cy;
        Rgb c=look.disc*(1.08f-0.16f*clamp01((dy+D)/(2*D)));
        const KeyId part=std::fabs(dx)>std::fabs(dy) ? (dx<0 ? keyIdLeft : keyIdRight) : (dy<0 ? keyIdUp : keyIdDown);
        return down(part) ? c*0.62f : c;
    });
    // Three small marks on each side of the disc.
    for(int k=0;k<4;++k) {
        const float ux=k==2 ? -1.f : k==3 ? 1.f : 0.f,uy=k==0 ? -1.f : k==1 ? 1.f : 0.f;
        for(int m=-1;m<=1;++m) {
            const float mx=cx+ux*D*0.8f+uy*m*5.f,my=cy+uy*D*0.8f+ux*m*5.f;
            canvas.paint(mx-3,my-3,mx+3,my+3,[&](float x,float y) {return canvas.edge(std::hypot(x-mx,y-my)-1.3f)*0.8f;},
                         [&](float,float,Rgb) {return look.ring*0.9f;});
        }
    }
    const SDL_Rect s=profile.select;
    const float sx=ox+s.x+s.w*0.5f,sy=s.y+s.h*0.5f;
    canvas.paint(sx-s.w*0.5f-3,sy-s.h*0.5f-3,sx+s.w*0.5f+3,sy+s.h*0.5f+4,[&](float x,float y) {
        return canvas.edge(std::hypot(x-sx,y-sy-1)-s.w*0.5f-1.5f)*0.7f;
    },[&](float,float,Rgb) {return look.disc*0.45f;});
    face(sx,sy,s.w*0.5f,look.centre,down(keyIdSelect));
}
const CasioPalmLook casioE55Look{Rgb{112,114,120},Rgb{196,198,204},Rgb{40,42,48},Rgb{52,54,60},Rgb{36,38,44},Rgb{150,152,160}};
const CasioPalmLook casioE700Look{Rgb{72,74,82},Rgb{200,202,208},Rgb{186,188,194},Rgb{170,172,178},Rgb{186,188,194},Rgb{70,72,80}};
const CasioPalmLook casioEm500Look{Rgb{118,112,140},Rgb{198,198,206},Rgb{184,184,192},Rgb{168,168,176},Rgb{184,184,192},Rgb{82,78,100}};

// A point of a smooth outline; corner ones stay sharp.
struct Be300Point { float x, y; bool corner; };
using Be300Line=std::vector<std::array<float,2>>;
// A curve through the points (Catmull-Rom), closed or open. Corners end one curve and start the next.
Be300Line be300Curve(const std::vector<Be300Point>& p, bool closed) {
    const int n=int(p.size()),last=closed ? n : n-1;
    auto at=[&](int i) {return p[size_t(closed ? (i+n)%n : std::max(0,std::min(n-1,i)))];};
    Be300Line line;
    for(int i=0;i<last;++i) {
        const auto b=at(i),c=at(i+1),a=b.corner ? b : at(i-1),d=c.corner ? c : at(i+2);
        for(int k=0;k<6;++k) {
            const float t=k/6.f,t2=t*t,t3=t2*t;
            auto mixed=[&](float A,float B,float C,float D) {
                return 0.5f*(2*B+(C-A)*t+(2*A-5*B+4*C-D)*t2+(3*B-A-3*C+D)*t3);
            };
            line.push_back({mixed(a.x,b.x,c.x,d.x),mixed(a.y,b.y,c.y,d.y)});
        }
    }
    if(!closed)line.push_back({p.back().x,p.back().y});
    return line;
}
// Signed distance to a closed line, or the plain distance to an open one.
float be300Distance(const Be300Line& p, bool closed, float x, float y) {
    float d=1e9f;
    bool inside=false;
    for(size_t i=0,n=p.size();i+1<n+(closed ? 1 : 0);++i) {
        const auto& a=p[i];
        const auto& b=p[(i+1)%n];
        d=std::min(d,segment(x,y,a[0],a[1],b[0],b[1]));
        if((a[1]>y)!=(b[1]>y) && x<(b[0]-a[0])*(y-a[1])/(b[1]-a[1])+a[0])inside=!inside;
    }
    return closed && inside ? -d : d;
}

// The BE-300's printed icons, each a light shape with a dark outline over a purple disc. fill and
// ink are distances in units from the cell's middle.
struct Be300Icon { float fill, ink; };
struct Be300Print { float scale, x, y, disc; };
const Be300Print be300Print[casioBe300IconCount]={{1.15f,-3,-1.5f,4},{1.15f,2,-1,4},{1.32f,6,4.5f,4.5f},{1.32f,5,4.5f,4.5f},
                                                  {1.45f,9,4,4},{1.4f,-1,2.5f,4},{1.28f,-3,2,2}};
Be300Icon be300Icon(int which, float u, float v) {
    const float line=1.0f;
    switch(which) {
        case 0: {
            // Calendar: a page of dots tilted back on its stand, two rings on top.
            const std::array<std::array<float,2>,4> page{{{-17,-9},{12,-22},{20,2},{-9,16}}},
                stand{{{-20,-7},{-16,-4},{-10,15},{-22,9}}};
            const float body=polygon(u,v,page);
            float ink=std::min(std::fabs(body)-line,polygon(u,v,stand));
            for(int r=0;r<2;++r)ink=std::min(ink,std::max(std::fabs(std::hypot(u+8-13*r,v+15+6*r)-3.2f)-0.7f,v+13.5f+6*r));
            for(int i=0;i<5;++i)for(int j=0;j<4;++j)
                ink=std::min(ink,std::hypot(u-(-11.5f+5.2f*i+1.8f*j),v-(-5.2f-2.4f*i+4.8f*j))-1.1f);
            return {body,ink};
        }
        case 1: {
            // Contacts: a card with lines of writing, held by its corner between finger and thumb.
            const std::array<std::array<float,2>,4> card{{{-22,-11},{4,-25},{18,-11},{-7,2}}};
            const float body=polygon(u,v,card);
            float ink=std::fabs(body)-line;
            ink=std::min(ink,segment(u,v,-6,-13,1,-17)-0.7f);
            for(int i=0;i<4;++i)ink=std::min(ink,segment(u,v,-7+5.f*i,-7.5f-2.6f*i,-5+5.f*i,-8.5f-2.6f*i)-0.7f);
            ink=std::min(ink,segment(u,v,-1,-4,10,-10)-0.7f);
            ink=std::min(ink,segment(u,v,-18,2,-12,-5)-3.6f);
            ink=std::min(ink,segment(u,v,-17,3,-16,12)-4.2f);
            ink=std::min(ink,segment(u,v,-8,7,-3,3)-2.0f);
            return {body,std::min(ink,segment(u,v,-5,12,0,8)-1.5f)};
        }
        case 2: {
            // Tasks: a clipboard with a tick.
            const std::array<std::array<float,2>,4> board{{{-18,-17},{3,-25},{3,7},{-18,16}}},
                clip{{{-12,-19.3f},{-3,-22.7f},{-3,-17.5f},{-12,-14}}};
            const float body=polygon(u,v,board);
            float ink=std::min(std::fabs(body)-line,std::fabs(polygon(u,v,clip))-0.9f);
            ink=std::min(ink,segment(u,v,-11,-4,-8.5f,0)-1.2f);
            return {body,std::min(ink,segment(u,v,-8.5f,0,-4,-9)-1.2f)};
        }
        case 3: {
            // Notes: a sheet of paper and a pencil writing on it.
            const std::array<std::array<float,2>,4> sheet{{{-18,-16},{4,-24},{4,7},{-18,16}}};
            const std::array<std::array<float,2>,3> tip{{{-3,-3.5f},{-1.5f,-9.5f},{2.8f,-5.8f}}};
            const float body=polygon(u,v,sheet);
            float ink=std::min(std::fabs(body)-line,polygon(u,v,tip));
            return {body,std::min(ink,segment(u,v,1.5f,-8.6f,8,-17.5f)-2.7f)};
        }
        case 4: {
            // Mail: a sealed envelope.
            const std::array<std::array<float,2>,4> cover{{{-20,-10},{4,-22},{4,1},{-20,13}}};
            const float body=polygon(u,v,cover);
            float ink=std::fabs(body)-line;
            ink=std::min(ink,segment(u,v,-20,-10,-7,-4.5f)-line);
            ink=std::min(ink,segment(u,v,-7,-4.5f,4,-22)-line);
            ink=std::min(ink,segment(u,v,-20,13,-10.5f,-6)-0.8f);
            return {body,std::min(ink,segment(u,v,4,1,-3.5f,-10)-0.8f)};
        }
        case 5: {
            // Internet: a planet with a ring round it, its far side hidden.
            const float ball=std::hypot(u+2,v+5)-11.3f,ca=std::cos(degrees(-33)),sa=std::sin(degrees(-33));
            const float a=(u+2)*ca+(v+5)*sa,b=-(u+2)*sa+(v+5)*ca;
            const float ring=std::fabs(ellipse(a,b,19.5f,4.6f))-line;
            return {ball,std::min(std::fabs(ball)-line,b<0 ? std::max(ring,-ball) : ring)};
        }
        default: {
            // Control Panel: a screwdriver crossed over a spanner.
            const float jaw=std::max(std::hypot(u-5,v+20)-7.4f,-(segment(u,v,6.5f,-22,11,-31)-3.1f));
            const float spanner=std::min(jaw,std::min(segment(u,v,2,-14,-4,2)-2.2f,segment(u,v,-5,3,-10,13)-3.2f));
            const float driver=std::min({segment(u,v,-10,-24,-8,-20)-2.8f,segment(u,v,-8,-20,-2,-7)-1.6f,
                                         segment(u,v,-1,-4,6,8)-3.6f});
            const float ink=std::min(std::fabs(driver)-line,std::max(std::fabs(spanner)-line,-driver));
            return {std::min(spanner,driver),ink};
        }
    }
}

// Casio BE-300: a grey glass strip with the printed icons, then a charcoal face between silver
// rails, silver leaf keys following a moulded seam, and a silver cursor diamond with a tick on
// each side. A held key or diamond quarter darkens, and so does a held icon's cell.
void paintCasioBe300Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float W=width,H=profile.height,ox=(width-profile.width)/2,G=casioBe300GlassBottom,B=casioBe300ChinBottom;
    const Rgb face{58,60,63},rail{182,184,190},seamColour{20,21,23},top{222,223,226},bottom{170,171,176},ink{52,53,58};
    // The left half's shapes; the right half mirrors them.
    static const Be300Line menuKey=be300Curve({{28.8f,143.0f,false},
        {43.8f,148.1f,false},{60.3f,159.2f,false},{75.3f,175.4f,false},{85.2f,190.4f,false},{91.8f,203.6f,true},{72.3f,200.6f,false},{51.3f,196.4f,false},{33.9f,192.5f,false},{27.3f,181.4f,false},{23.4f,165.5f,false},{24.3f,152.6f,false}},true);
    static const Be300Line okKey=be300Curve({{103.8f,217.1f,true},{123.3f,218.3f,false},
        {139.8f,221.6f,false},{153.9f,230.0f,false},{163.5f,243.5f,false},{170.1f,260.0f,false},{174.3f,279.8f,true},{159.3f,272.6f,false},{141.3f,260.6f,false},{123.3f,243.5f,false}},true);
    static const Be300Line seam=be300Curve({{28.8f,139.4f,false},
        {45.9f,144.8f,false},{63.9f,156.8f,false},{79.5f,173.6f,false},{89.7f,189.5f,false},{97.5f,207.5f,true},{123.3f,210.5f,false},{144.3f,213.2f,false},{161.1f,222.5f,false},{171.9f,239.0f,false},{177.3f,260.0f,false},{180.9f,282.5f,true},{201.3f,290.0f,false},{222.3f,293.6f,false},{240.0f,294.5f,false}},false);
    static const Be300Line diamond=[] {
        std::vector<Be300Point> p={{240.0f,138.5f,false},{223.8f,139.7f,false},{207.3f,144.5f,false},{191.7f,152.6f,false},{178.8f,162.5f,false},{173.7f,176.0f,false},{177.3f,191.6f,false},{187.8f,209.0f,false},{202.8f,224.6f,false},{222.3f,235.4f,false},{240.0f,238.1f,false}};
        for(size_t i=p.size()-2;i>0;--i)p.push_back({480-p[i].x,p[i].y,false});
        return be300Curve(p,true);
    }();
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto folded=[&](float x) {return std::min(x-ox,ox+480-x);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    // The case: charcoal between the rails, which widen towards the foot.
    auto body=[&](float x,float y) {return deviceRoundedDistance({int(ox),-60,480,int(B)+60},15,x,y);};
    canvas.paint(ox,0,ox+480,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-G)/(B-G)),edge=26+9*t+14*t*t,d=folded(x)-edge;
        Rgb c=mix(rail,face+Rgb{2,2,2}*speckle(x,y),canvas.edge(-d));
        c=c*(1-0.5f*canvas.edge(std::fabs(d)-0.7f));
        return c*(1-0.3f*std::pow(clamp01(1+body(x,y)/5),2.f));
    });
    // The seam and the recess round the diamond.
    canvas.paint(ox+20,G,ox+460,B,[&](float x,float y) {return canvas.edge(be300Distance(seam,false,folded(x),y)-2.6f);},
                 [&](float,float,Rgb) {return seamColour;});
    canvas.paint(ox+155,G,ox+325,B,[&](float x,float y) {return clamp01((11-be300Distance(diamond,true,x-ox,y))/2);},
                 [&](float,float,Rgb) {return Rgb{34,35,38};});
    auto silver=[&](float x,float y,float d,float y0,float y1,float held) {
        Rgb c=mix(top,bottom,clamp01((y-y0)/(y1-y0)))+Rgb{2,2,2}*speckle(x,y);
        c=c*(1-0.35f*clamp01(1+d/2.2f));
        return c*(1-0.34f*held);
    };
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b) || b.bounds.y<G)continue;
        const SDL_Rect r=b.bounds;
        const auto& shape=b.key==keyIdHome || b.key==keyIdPower ? menuKey : okKey;
        const bool held=down(b.key);
        auto d=[&](float x,float y) {return be300Distance(shape,true,folded(x),y);};
        const float x0=ox+r.x-4,x1=ox+r.x+r.w+4,y0=r.y-4,y1=r.y+r.h+4;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y)-1.6f);},
                     [&](float,float,Rgb) {return seamColour;});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},
                     [&](float x,float y,Rgb) {return silver(x,y,d(x,y),r.y,r.y+r.h,held);});
        // The mark, turned to follow the key.
        const bool right=b.key==keyIdPower || b.key==keyIdBack,leaf=b.key==keyIdHard1 || b.key==keyIdBack;
        const float px=right ? ox+480-(leaf ? 144 : 49) : ox+(leaf ? 144 : 49),py=leaf ? 245 : 174.5f;
        const float turn=degrees(leaf ? (right ? -46 : 46) : right ? 0 : -14),ca=std::cos(turn),sa=std::sin(turn);
        canvas.paint(px-26,py-26,px+26,py+26,[&](float x,float y) {
            const float u=(x-px)*ca+(y-py)*sa,v=-(x-px)*sa+(y-py)*ca;
            float m;
            if(leaf)m=tg50TextDistance(right ? "ESC" : "OK",u,v+5.7f,1.9f)-0.9f;
            else if(right)m=std::min(std::fabs(std::hypot(u,v)-9.5f)-0.9f,segment(u,v,0,-4.5f,0,4.5f)-1.0f);
            else {
                // Top Menu: a small rocket, pointed nose, two fins and a flame.
                const std::array<std::array<float,2>,5> hull{{{0,-14},{5,-7},{5,4},{-5,4},{-5,-7}}};
                m=std::fabs(polygon(u,v,hull))-0.9f;
                m=std::min(m,std::hypot(u,v+4)-1.7f);
                m=std::min(m,segment(u,v,-5,1,-8.5f,7)-0.9f);
                m=std::min(m,segment(u,v,5,1,8.5f,7)-0.9f);
                m=std::min(m,segment(u,v,0,7.5f,0,12)-1.1f);
            }
            return canvas.edge(m)*0.85f;
        },[&](float,float,Rgb) {return held ? ink*0.6f : ink;});
    }
    // The diamond: a raised rim round a shallow dish, and a tick on each side.
    SDL_Rect n=profile.navigator;n.x+=int(ox);
    auto dd=[&](float x,float y) {return be300Distance(diamond,true,x-ox,y);};
    canvas.paint(n.x-3,n.y-3,n.x+n.w+3,n.y+n.h+3,[&](float x,float y) {return canvas.edge(dd(x,y)-2);},
                 [&](float,float,Rgb) {return seamColour;});
    canvas.paint(n.x-1,n.y-1,n.x+n.w+1,n.y+n.h+1,[&](float x,float y) {return canvas.edge(dd(x,y));},
                 [&](float x,float y,Rgb) {
        const float d=dd(x,y),t=clamp01((y-n.y)/n.h);
        Rgb c=silver(x,y,d,n.y,n.y+n.h,navigatorHeld(n,x,y,pressed));
        // Inside the rim the dish is lit from below.
        const float dish=clamp01((-d-9)/3);
        c=c*(1-dish*(0.15f-0.2f*t));
        return c*(1-0.16f*clamp01(1-std::fabs(d+10)/1.6f)*(1-t*0.5f));
    });
    const float ticks[4][4]={{240,146,240,159},{240,218,240,231},{180,176,193,176},{287,176,300,176}};
    for(const auto& t:ticks)
        canvas.paint(ox+t[0]-3,t[1]-3,ox+t[2]+3,t[3]+3,[&](float x,float y) {
            return canvas.edge(segment(x-ox,y,t[0],t[1],t[2],t[3])-1.0f)*0.85f;
        },[&](float,float,Rgb) {return ink;});
    // The glass strip, over the case.
    canvas.paint(ox,0,ox+480,G+6,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance({int(ox)-4,-30,488,int(G)+34},10,x,y));
    },[&](float,float,Rgb) {return Rgb{30,31,34};});
    canvas.paint(ox,0,ox+480,G,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance({int(ox),-30,480,int(G)+30},7,x,y));
    },[&](float x,float y,Rgb) {return Rgb{164,162,155}+Rgb{2,2,2}*speckle(x,y);});
    canvas.paint(ox,0,ox+480,4,[&](float,float y) {return canvas.edge(y-1.5f)*0.85f;},
                 [](float,float,Rgb) {return Rgb{30,31,34};});
    for(int i=0;i<casioBe300IconCount;++i) {
        const auto* b=std::find_if(profile.buttons,profile.buttons+profile.count,
                                   [&](const DeviceButton& k) {return k.key==casioBe300IconKey(i);});
        const float x0=ox+b->bounds.x,x1=x0+b->bounds.w,y0=b->bounds.y,y1=y0+b->bounds.h,cx=(x0+x1)*0.5f,cy=(y0+y1)*0.5f;
        const bool held=down(b->key);
        if(held)canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(
                             {int(x0)+3,int(y0)+2,int(x1-x0)-6,int(y1-y0)-4},6,x,y));},[](float,float,Rgb c) {return c*0.68f;});
        // The print is centred on the glass, a little above the cell's middle. Each glyph's size and
        // place are measured; its disc is behind it, lower right.
        const float my=cy-4;
        const auto& at=be300Print[i];
        const float k=at.scale,ix=cx+at.x,iy=my+at.y;
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx-at.disc,y-my-5.5f)-21.5f);},
                     [&](float,float,Rgb) {return held ? Rgb{66,54,118} : Rgb{90,76,152};});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(be300Icon(i,(x-ix)/k,(y-iy)/k).fill*k);},
                     [&](float,float,Rgb) {return held ? Rgb{170,176,178} : Rgb{208,215,216};});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(be300Icon(i,(x-ix)/k,(y-iy)/k).ink*k);},
                     [&](float,float,Rgb) {return Rgb{28,27,32};});
        // A dotted line between neighbours.
        if(i)for(int dot=0;dot<9;++dot) {
            const float dy=my+(dot-4)*10.5f;
            canvas.paint(x0-4,dy-4,x0+4,dy+4,[&](float x,float y) {return canvas.edge(std::hypot(x-x0,y-dy)-2.1f);},
                         [](float,float,Rgb) {return Rgb{206,208,202};});
        }
    }
}

// Philips Nino 300: champagne silver body to rounded lower corners, a dark grey oval key with a
// small raised triangle.
void paintPhilipsNinoControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    paintChinBody(canvas,W,H,ox-60.f,ox+profile.width+40.f,float(ninoChinBottom),70,46,Rgb{200,194,182},Rgb{188,182,170},3);
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.5f)*0.85f;},[](float,float,Rgb) {return Rgb{60,58,54};});
    const SilverKeyLook key{Rgb{40,38,36},Rgb{116,116,120},Rgb{76,76,80},Rgb{8,8,10},Rgb{222,216,204},
                            Rgb{200,200,204},Rgb{160,160,164},1.4f,0.72f,0.15f};
    const auto& b=profile.buttons[0];
    SDL_Rect r=b.bounds;r.x+=ox;
    const bool held=(pressed&deviceKeyBit(b.key))!=0;
    paintSilverKey(canvas,r,deviceButtonCorner(profile,b),held,b.icon,1,key,false);
    const float tx=r.x+r.w*0.5f,ty=r.y+r.h*0.5f+(held ? 0.7f : 0);
    canvas.paint(tx-9,ty-9,tx+9,ty+9,[&](float x,float y) {
        return canvas.edge(std::max(y-ty-4.f,(y-ty)*-0.5f+std::fabs(x-tx)*0.9f-3.5f));
    },[&](float,float,Rgb) {return held ? key.inkHeld : key.ink;});
}

// Newton silkscreens: the icons printed on the digitiser glass under the LCD, each in a pale disc
// with its name under it, and the scroll arrows and Overview dot in a column. A held icon's disc
// darkens. The case shows under the glass in one body colour.
struct NewtonSilkLook {
    Rgb body, glass, disc, ink;
    const char* names[6];
};
const NewtonSilkLook newtonOmpLook{Rgb{30,31,33},Rgb{158,163,150},Rgb{176,180,168},Rgb{46,49,46},
                                   {"Names","Dates","Extras","Undo","Find","Assist"}};
// The PI-7000, from a photo: dark gunmetal case, pale greenish glass.
const NewtonSilkLook newtonPi7000Look{Rgb{64,66,70},Rgb{156,166,146},Rgb{176,180,168},Rgb{46,49,46},
                                      {"Names","Dates","Extras","Undo","Find","Assist"}};
// Siemens NotePhone: charcoal case, a greener glass, German names.
const NewtonSilkLook newtonNotePhoneLook{Rgb{58,61,63},Rgb{164,172,154},Rgb{180,188,170},Rgb{50,54,50},
                                         {"Kartei","Termine","Extras","Storno","Suchen","Assist."}};
// MessagePad 110, 120 and 130: dark grey with a green cast.
const NewtonSilkLook newtonLindyLook{Rgb{44,50,49},Rgb{156,160,148},Rgb{174,177,166},Rgb{44,47,44},
                                     {"Names","Dates","Extras","Undo","Find","Assist"}};
// Motorola Marco, from a photo: black case.
const NewtonSilkLook newtonMarcoLook{Rgb{30,31,34},Rgb{158,164,154},Rgb{176,181,170},Rgb{44,47,46},
                                     {"Names","Dates","Extras","Undo","Find","Assist"}};

// Icon outlines in a disc's own units, about 30 across, as a distance.
float newtonSilkIcon(int which, float u, float v) {
    switch(which) {
        case 0: {
            // Names: two cards, the front one lower right.
            const float front=box(u,v,-6,-3,13,10),back=box(u,v,-13,-10,6,3);
            return std::min(std::fabs(front)-1.1f,std::max(std::fabs(back)-1.1f,-front));
        }
        case 1: {
            // Dates: a page with two rings and a 1 on it.
            float d=std::fabs(box(u,v,-11,-8,11,12))-1.1f;
            d=std::min(d,segment(u,v,-5,-11,-5,-5)-1.2f);
            d=std::min(d,segment(u,v,5,-11,5,-5)-1.2f);
            return std::min(d,tg50TextDistance("1",u,v+1,1.6f)-1.1f);
        }
        case 2: {
            // Extras: an open-topped box drawn in perspective.
            float d=std::fabs(box(u,v,-13,-2,6,12))-1.1f;
            d=std::min(d,segment(u,v,-13,-2,-7,-9)-1.1f);
            d=std::min(d,segment(u,v,-7,-9,12,-9)-1.1f);
            d=std::min(d,segment(u,v,12,-9,6,-2)-1.1f);
            d=std::min(d,segment(u,v,12,-9,12,5)-1.1f);
            return std::min(d,segment(u,v,12,5,6,12)-1.1f);
        }
        case 3: {
            // Undo: a squiggle, a small loop on top of a curve that swings back left.
            float d=arc(u,v,1,-6,5,degrees(100),degrees(400));
            d=std::min(d,arc(u,v,-3,3,6,degrees(-70),degrees(140)));
            return std::min(d,segment(u,v,-7.6f,6.9f,-9,10))-1.2f;
        }
        case 4:
            // Find: a magnifying glass, its handle down to the left.
            return std::min(std::fabs(std::hypot(u-3,v+3)-8)-1.2f,segment(u,v,-3,3,-11,11)-1.8f);
        default: {
            // Assist: a plain bulb on a short screw base.
            float d=arc(u,v,0,-4,8,degrees(135),degrees(405))-1.1f;
            d=std::min(d,segment(u,v,-5.7f,1.7f,-3.5f,6)-1.1f);
            d=std::min(d,segment(u,v,5.7f,1.7f,3.5f,6)-1.1f);
            d=std::min(d,segment(u,v,-3.5f,6,3.5f,6)-1.1f);
            d=std::min(d,segment(u,v,-3,9,3,9)-1.1f);
            return std::min(d,segment(u,v,-1.5f,12,1.5f,12)-1.1f);
        }
    }
}

void paintNewtonSilkControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                             const NewtonSilkLook& look) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    const auto g=newtonSilkGeometry(profile.style);
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return look.body*(1.04f-0.1f*clamp01(y/H))+Rgb{2,2,2}*speckle(x,y);
    });
    // The glass, its lower edge bowed down in the middle, with a dark seam where it meets the case.
    const float cx=ox+profile.width*0.5f,half=profile.width*0.5f;
    auto edgeY=[&](float x) {const float t=clamp01(std::fabs(x-cx)/half);return g.glassBottom+g.glassDip*(1-t*t);};
    canvas.paint(0,0,W,g.glassBottom+g.glassDip+4.f,[&](float x,float y) {return canvas.edge(y-edgeY(x)-1.5f);},
                 [&](float,float,Rgb) {return look.body*0.45f;});
    canvas.paint(0,0,W,g.glassBottom+g.glassDip+2.f,[&](float x,float y) {return canvas.edge(y-edgeY(x));},
                 [&](float x,float y,Rgb) {return look.glass*(1.02f-0.05f*clamp01(y/g.glassBottom))+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);});
    // The LCD's lower edge.
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.f)*0.6f;},[&](float,float,Rgb) {return look.ink;});
    auto ink=[&](float gx,float gy,float reach,auto distance) {
        canvas.paint(gx-reach,gy-reach,gx+reach,gy+reach,[&](float x,float y) {return canvas.edge(distance(x-gx,y-gy));},
                     [&](float,float,Rgb) {return look.ink;});
    };
    int icon=0;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        SDL_Rect r=b.bounds;r.x+=ox;
        const float kx=r.x+r.w*0.5f;
        const bool held=down(b.key);
        if(b.key==keyIdUp || b.key==keyIdDown || b.key==keyIdSelect) {
            const float ky=r.y+r.h*0.5f;
            if(held)canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
                return canvas.edge(std::hypot(x-kx,y-ky)-13);
            },[&](float,float,Rgb) {return look.disc*0.78f;});
            if(b.key==keyIdSelect)ink(kx,ky,8,[&](float u,float v) {return std::hypot(u,v)-4.5f;});
            else {
                const float s=b.key==keyIdUp ? 1 : -1;
                ink(kx,ky,14,[&](float u,float v) {
                    v*=s;
                    const std::array<std::array<float,2>,7> a{{{0,-11},{10,0},{4,0},{4,10},{-4,10},{-4,0},{-10,0}}};
                    return polygon(u,v,a);
                });
            }
            continue;
        }
        const float ky=r.y+30.f;
        canvas.paint(kx-28,ky-28,kx+28,ky+28,[&](float x,float y) {return canvas.edge(std::hypot(x-kx,y-ky)-25.5f);},
                     [&](float x,float y,Rgb) {
            const Rgb c=look.disc*(1.03f-0.06f*clamp01((y-ky+25)/50));
            return held ? c*0.74f : c+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        });
        const int which=icon++;
        ink(kx,ky,18,[&](float u,float v) {return newtonSilkIcon(which,u,v);});
        const char* name=look.names[which];
        const float size=std::min(1.9f,58/std::max(1.f,tg50TextWidth(name,1)));
        const float ty=r.y+r.h-20.f;
        ink(kx,ty+5,std::max(36.f,tg50TextWidth(name,size)*0.5f+3),[&](float u,float v) {
            return tg50TextDistance(name,u,v+3*size,size)-0.75f*size;
        });
    }
}

// Apple eMate 300: a dark translucent teal body, dark green-grey keys with white print, the Newton
// keys' words small.
const ClamLegend emateLegends[77]={
    {"close",""},{"extras",""},{"dock",""},{"send",""},{"receive",""},{"","",CM::up},{"overview",""},{"","",CM::down},
    {"undo",""},{"find",""},{"assist",""},{"","",CM::sunUp},{"power",""},
    {"1","!"},{"2","@"},{"3","#"},{"4","$"},{"5","%"},{"6","^"},{"7","&"},{"8","*"},{"9","("},{"0",")"},
    {"-","_"},{"=","+"},{"delete",""},
    {"tab",""},{"Q",""},{"W",""},{"E",""},{"R",""},{"T",""},{"Y",""},{"U",""},{"I",""},{"O",""},{"P",""},
    {"[","{"},{"]","}"},{"\\","|"},
    {"caps",""},{"A",""},{"S",""},{"D",""},{"F",""},{"G",""},{"H",""},{"J",""},{"K",""},{"L",""},{";",":"},{"'","\""},
    {"return",""},
    {"shift",""},{"Z",""},{"X",""},{"C",""},{"V",""},{"B",""},{"N",""},{"M",""},{",","<"},{".",">"},{"/","?"},
    {"shift",""},{"","",CM::up},
    {"ctrl",""},{"`","~"},{"option",""},{"cmd",""},{"",""},{"cmd",""},{"option",""},{"enter",""},
    {"","",CM::left},{"","",CM::down},{"","",CM::right},
};
const ClamKeyboardLook emateLook{Rgb{30,62,74},Rgb{26,52,62},Rgb{16,30,38},
    SilverKeyLook{Rgb{10,16,18},Rgb{74,94,92},Rgb{52,68,66},Rgb{8,8,10},Rgb{40,74,84},Rgb{230,236,234},Rgb{184,190,188},
                  0.9f,0.72f,0.08f},
    Rgb{230,236,234},Rgb{230,236,234},Rgb{230,236,234}};

void paintEmate300Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                           const DeviceControlView& view) {
    if(!view.keyboard)return;
    paintClamBase(canvas,profile,width,emateLook,4,18,24,210,0,emateLook.body);
    paintClamKeys(canvas,profile,(width-profile.width)/2,pressed,emateLegends,std::size(emateLegends),emateLook);
}

// Magic Cap machines: one dark case colour to rounded lower corners, the keys dark plastic in
// a shallow well.
struct MagicCapLook {
    Rgb body;
    SilverKeyLook key;
    bool optionPrint;
};
const MagicCapLook magicLinkLook{Rgb{76,78,84},
    SilverKeyLook{Rgb{22,22,26},Rgb{70,72,78},Rgb{54,56,62},Rgb{8,8,10},Rgb{98,100,106},Rgb{0,0,0},Rgb{0,0,0},
                  1.6f,0.7f,0.1f},true};
const MagicCapLook envoyLook{Rgb{48,48,52},
    SilverKeyLook{Rgb{12,12,14},Rgb{58,58,62},Rgb{40,40,44},Rgb{6,6,8},Rgb{72,72,76},Rgb{0,0,0},Rgb{0,0,0},
                  1.4f,0.7f,0.15f},false};

void paintMagicCapControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                           const MagicCapLook& look) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    paintChinBody(canvas,W,H,ox-36.f,ox+profile.width+36.f,H-5,70,40,look.body,look.body,2);
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.5f)*0.85f;},[](float,float,Rgb) {return Rgb{20,20,22};});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        SDL_Rect r=b.bounds;r.x+=ox;
        paintSilverKey(canvas,r,deviceButtonCorner(profile,b),(pressed&deviceKeyBit(b.key))!=0,b.icon,1,look.key,false);
        if(!look.optionPrint)continue;
        const float tx=r.x+r.w*0.5f,ty=r.y-15.f;
        canvas.paint(tx-24,ty-3,tx+24,ty+10,[&](float x,float y) {
            return canvas.edge(tg50TextDistance("OPTION",x-tx,y-ty,0.95f)-0.45f);
        },[](float,float,Rgb) {return Rgb{150,152,156};});
    }
}

// Sony Ericsson P800, P900 and P910: the body colour round the flip plate with a dark seam. The
// P900 has slim bar keys with their print above them on a silver flip, the P910 boxed keys with the
// print on them, the P800 a clear pale blue flip with pill studs showing the LCD's keypad through
// them, on the champagne silver side rails (only its top cap and flip are blue). The Jog Dial and
// Back are on the CLIE side tab in the body colour (paintP900Column).
enum class P900Keys { bars, boxes, studs };
struct P900Look {
    Rgb body, flip, ink;
    SilverKeyLook key;
    P900Keys keys;
};
const P900Look p900Look{Rgb{50,54,80},Rgb{184,186,190},Rgb{44,44,50},
    SilverKeyLook{Rgb{96,98,104},Rgb{218,220,224},Rgb{180,182,188},Rgb{20,20,24},Rgb{226,228,232},Rgb{44,44,50},
                  Rgb{30,30,34},1.3f,0.78f,0.1f},P900Keys::bars};
const P900Look p800Look{Rgb{205,195,185},Rgb{166,198,218},Rgb{38,48,60},
    SilverKeyLook{Rgb{118,150,172},Rgb{232,240,245},Rgb{200,218,230},Rgb{12,14,16},Rgb{200,222,236},Rgb{38,48,60},
                  Rgb{28,36,46},1.1f,0.84f,0.12f},P900Keys::studs};
const P900Look p910Look{Rgb{108,110,118},Rgb{168,170,176},Rgb{40,40,46},
    SilverKeyLook{Rgb{90,92,98},Rgb{206,208,212},Rgb{178,180,186},Rgb{20,20,24},Rgb{200,202,206},Rgb{40,40,46},
                  Rgb{28,28,32},1.3f,0.78f,0.08f},P900Keys::boxes};

const P900Look& p900LookFor(DeviceControlStyle style) {
    return style==DeviceControlStyle::p800 ? p800Look
         : style==DeviceControlStyle::p910 || style==DeviceControlStyle::p910Open ? p910Look : p900Look;
}
bool p900Style(DeviceControlStyle style) {
    return style==DeviceControlStyle::p900 || style==DeviceControlStyle::p800 || style==DeviceControlStyle::p910 ||
           style==DeviceControlStyle::p910Open;
}
// The body round the flip, painted over the whole canvas so the jog column beside it meets it
// with no seam.
Rgb p900BodyAt(const P900Look& look, float x, float y) {return look.body+Rgb{2,2,2}*speckle(x,y);}

void paintP900Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       const P900Look& look) {
    const int ox=(width-profile.width)/2;
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    const bool studs=look.keys==P900Keys::studs,boxes=look.keys==P900Keys::boxes;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto ink=[&](float x0,float y0,float x1,float y1,Rgb colour,auto distance) {
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(distance(x,y));},[&](float,float,Rgb) {return colour;});
    };
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return p900BodyAt(look,x,y);
    });
    const float fh=float(profile.keyboardHeight);
    {
        // The flip plate, its top corners rounded, a dark seam round it. The P800's clear plate has
        // a light rim where its edge catches the light.
        const SDL_Rect plate{ox+2,2,profile.width-4,int(fh)-8};
        auto d=[&](float x,float y) {return deviceRoundedDistance(plate,22,x,y);};
        canvas.paint(plate.x-3,0,plate.x+plate.w+3,fh,[&](float x,float y) {return canvas.edge(d(x,y)-1.6f)*0.8f;},
                     [&](float,float,Rgb) {return look.body*0.5f;});
        canvas.paint(plate.x,plate.y,plate.x+plate.w,plate.y+plate.h,[&](float x,float y) {return canvas.edge(d(x,y));},
                     [&](float x,float y,Rgb) {return look.flip*(1.03f-0.06f*clamp01(y/fh))+Rgb{2,2,2}*speckle(x,y);});
        if(studs)canvas.paint(plate.x,plate.y,plate.x+plate.w,plate.y+plate.h,
                              [&](float x,float y) {return canvas.edge(std::fabs(d(x,y)+2.4f)-1.2f)*0.7f;},
                              [&](float,float,Rgb) {return Rgb{222,236,244};});
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            if(b.section!=DeviceControlSection::keyboard)continue;
            SDL_Rect r=b.bounds;r.x+=ox;
            const bool held=down(b.key);
            const int n=int(b.key)-int(p900Key(0));
            const float cx=r.x+r.w*0.5f,sink=held ? 0.7f : 0;
            if(n<4) {
                paintSilverKey(canvas,r,deviceButtonCorner(profile,b),held,b.icon,1,look.key,false);
                const float cy=r.y+r.h*0.5f+sink;
                const Rgb c=held ? look.key.inkHeld : look.ink;
                if(n==0 || n==2) {
                    const char* t=n ? "C" : "OK";
                    ink(cx-20,cy-8,cx+20,cy+8,c,[&](float x,float y) {return tg50TextDistance(t,x-cx,y-cy+4.2f,1.4f)-1.1f;});
                } else ink(cx-14,cy-12,cx+14,cy+12,c,[&](float x,float y) {
                    return iconDistance(b.icon,(x-cx)/1.3f,(y-cy)/1.3f)*1.3f-1.f;
                });
                continue;
            }
            // 1 to 9, *, 0, #: the digit big, the letters small beside it.
            static const char* const letters[12]={"","ABC","DEF","GHI","JKL","MNO","PQRS","TUV","WXYZ","a/A","+","_"};
            static const char* const p800Letters[12]={"","ABC","DEF","GHI","JKL","MNO","PQRS","TUV","WXYZ","a/A","+","@"};
            const char* digit=b.label;
            const char* small=(studs ? p800Letters : letters)[n-4];
            SDL_Rect key=r;
            float ty=r.y+8.f;
            if(boxes || studs)ty=r.y+r.h*0.5f-6.f+sink;
            else {
                key.y=r.y+r.h-20;key.h=17;key.x+=4;key.w-=8;
                // The bar sits in a dark recess that shades it most underneath, so it reads as a raised rail.
                canvas.paint(key.x-6,key.y-5,key.x+key.w+6,key.y+key.h+7,[&](float x,float y) {
                    return canvas.edge(deviceRoundedDistance(key,8.5f,x,y-1.2f)-3.4f)*0.75f;
                },[&](float,float,Rgb) {return Rgb{36,38,46};});
            }
            SilverKeyLook bar=look.key;
            if(!boxes && !studs) {bar.groove=Rgb{22,22,28};bar.lip=Rgb{58,60,70};bar.grooveWidth=2.2f;}
            paintSilverKey(canvas,key,boxes || studs ? deviceButtonCorner(profile,b) : 8.5f,held,b.icon,1,bar,false);
            const Rgb c=look.keys!=P900Keys::bars && held ? look.key.inkHeld : look.ink;
            // 1 carries the voicemail mark: an envelope and a tape reel pair.
            const bool voicemail=n==4;
            const float dw=tg50TextWidth(digit,2.2f),sw=voicemail ? 17.f : tg50TextWidth(small,1.15f);
            const float x0=cx-(dw+6+sw)*0.5f;
            ink(x0-2,ty-2,x0+dw+2,ty+15,c,[&](float x,float y) {return tg50TextDistance(digit,x-x0-dw*0.5f,y-ty,2.2f)-1.2f;});
            if(voicemail) {
                const float sx=x0+dw+6,sy=ty+4.5f;
                ink(sx-2,sy-2,sx+sw+2,sy+10,c,[&](float x,float y) {
                    const float u=x-sx,v=y-sy;
                    const float envelope=std::min(std::fabs(box(u,v,0.5f,0.5f,9.5f,7.5f)),
                                                  std::min(segment(u,v,0.5f,0.5f,5,4.2f),segment(u,v,5,4.2f,9.5f,0.5f)));
                    const float tape=std::min({ring(u,v,12.5f,5,1.8f),ring(u,v,16,5,1.8f),segment(u,v,12.5f,6.8f,16,6.8f)});
                    return std::min(envelope,tape)-0.55f;
                });
            } else if(*small) {
                const float sx=x0+dw+6,sy=ty+5.5f;
                ink(sx-2,sy-2,sx+sw+2,sy+9,c,[&](float x,float y) {return tg50TextDistance(small,x-sx-sw*0.5f,y-sy,1.15f)-0.7f;});
            }
            if(boxes && n==8) {
                // The P910's raised nub on 5, between the digit and its letters.
                const float nx=x0+dw+3.f,ny=ty+2.f;
                ink(nx-3,ny-3,nx+3,ny+3,c*0.9f+look.key.faceTop*0.1f,[&](float x,float y) {return std::hypot(x-nx,y-ny)-1.5f;});
            }
        }
    }
}
// The P910's thumb keyboard with the flip open: the flip plate as on the face, light boxed keys with
// the letter low and its number or symbol small above it in maroon, the arrow keys drawn, and 123 in maroon.
float revoTextWidth(const char* text, float size);
float revoTextDistance(const char* text, float x, float y, float size);
void paintP910Keyboard(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const P900Look& look=p910Look;
    const int ox=(width-profile.width)/2;
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    auto ink=[&](float x0,float y0,float x1,float y1,Rgb colour,auto distance) {
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(distance(x,y));},[&](float,float,Rgb) {return colour;});
    };
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return p900BodyAt(look,x,y);
    });
    const float fh=float(profile.keyboardHeight);
    const SDL_Rect plate{ox+2,2,profile.width-4,int(fh)-8};
    auto d=[&](float x,float y) {return deviceRoundedDistance(plate,16,x,y);};
    canvas.paint(plate.x-3,0,plate.x+plate.w+3,fh,[&](float x,float y) {return canvas.edge(d(x,y)-1.6f)*0.8f;},
                 [&](float,float,Rgb) {return look.body*0.5f;});
    canvas.paint(plate.x,plate.y,plate.x+plate.w,plate.y+plate.h,[&](float x,float y) {return canvas.edge(d(x,y));},
                 [&](float x,float y,Rgb) {return look.flip*(1.03f-0.06f*clamp01(y/fh))+Rgb{2,2,2}*speckle(x,y);});
    static const char* const small[30]={"1","2","3","4","5","6","7","8","9","0",
                                        "!","\"","\xa3","$","\xe2\x82\xac","_",":",";","'","",
                                        "@","/","*","(",")","-","+","?","#",""};
    const SilverKeyLook maroon{Rgb{70,40,46},Rgb{150,82,96},Rgb{124,62,76},Rgb{14,8,10},Rgb{196,198,204},
                               Rgb{240,232,234},Rgb{220,210,212},1.3f,0.8f,0.08f};
    // Numbers and symbols are printed in the 123 key's maroon.
    const Rgb secondary{140,38,74};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::keyboard)continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        const bool held=(pressed&deviceKeyBit(b.key))!=0;
        const int n=int(b.key)-int(p910ThumbKey(0));
        const SilverKeyLook& kl=n==32 ? maroon : look.key;
        paintSilverKey(canvas,r,deviceButtonCorner(profile,b),held,b.icon,1,kl,false);
        const Rgb c=held ? kl.inkHeld : kl.ink;
        const float cx=r.x+r.w*0.5f,sink=held ? 0.7f : 0;
        auto text=[&](const char* t,float x,float y,float size,float weight,Rgb colour) {
            // The euro sign is only in the Psion legend font, which takes UTF-8.
            const bool utf8=static_cast<unsigned char>(*t)>=0xc0;
            const float w=utf8 ? revoTextWidth(t,size) : tg50TextWidth(t,size);
            ink(x-w*0.5f-2,y-2,x+w*0.5f+2,y+6*size+2,colour,[&](float px,float py) {
                return (utf8 ? revoTextDistance(t,px-x,py-y,size) : tg50TextDistance(t,px-x,py-y,size))-weight;
            });
        };
        if(n==19 || n==29) {
            // Backspace: a left arrow. Enter: an arrow turning left from a stem on the right.
            const float cy=r.y+r.h*0.5f+sink;
            ink(cx-12,cy-12,cx+12,cy+12,c,[&](float u,float v) {
                u-=cx;v-=cy;
                const std::array<std::array<float,2>,3> head{{{-8,n==19 ? 0.f : 3.f},{-3,n==19 ? -4.f : -1.f},
                                                              {-3,n==19 ? 4.f : 7.f}}};
                return n==19 ? std::min(polygon(u,v,head),segment(u,v,-4,0,7,0)-1.1f)
                             : std::min({polygon(u,v,head),segment(u,v,-4,3,6,3)-1.1f,segment(u,v,6,3,6,-6)-1.1f});
            });
        } else if(n<30) {
            text(b.label,cx,r.y+r.h*0.52f+sink,1.7f,1.f,c);
            if(*small[n])text(small[n],cx,r.y+r.h*0.16f+sink,1.1f,0.65f,held ? secondary*0.8f : secondary);
        } else if(n==30) {
            // Caps: an up arrow before the word.
            const float cy=r.y+r.h*0.5f+sink,ax=r.x+11.f;
            ink(ax-7,cy-8,ax+7,cy+8,c,[&](float u,float v) {
                const std::array<std::array<float,2>,7> p{{{0,-6},{5,-1},{2,-1},{2,5},{-2,5},{-2,-1},{-5,-1}}};
                return polygon(u-ax,v-cy,p);
            });
            text("CAPS",cx+6,cy-3.6f,1.2f,0.6f,c);
        } else if(n==32)text("123",cx,r.y+r.h*0.5f-4.2f+sink,1.4f,0.75f,c);
    }
}
// The jog column beside the screen or the flip, in side tab units: the body all over, then the
// CLIE jog keys (paintClieJog).
void paintP900Column(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed) {
    const P900Look& look=p900LookFor(profile.style);
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return p900BodyAt(look,x,y);
    });
    paintClieJog(canvas,profile,0,pressed);
}

// Nokia N-Gage and N-Gage QD: one panel either side of the screen (ngageControls), in strip units, the right
// panel from x 290. Every key is drawn in a smooth shape fitted to the photo (NgageKey, NgageArc), light or dark,
// with a black groove round it; its hit rectangle (the profile's bounds) sits over it, corners reaching up to
// about 11 units into the groove.
// N-Gage: silver body, a grey dimpled face round the screen, a lighter plate under the round silver
// controller with orange arrows, silver keys with dark print. QD: olive rim, light grey face with a black arc
// on the left and black wells round the keys, a clear cross controller with orange dots.
// An N-Gage key cut from up to six lines and ellipses: kind 0 a line a*x+b*y+c (positive outside), 1 inside
// and 2 outside an ellipse centred on a,b with radii c,d turned by e radians. cx, cy is the legend's centre, x0 to
// y1 the area it covers.
struct NgageKey {
    int key;
    float cx, cy;
    int x0, y0, x1, y1;
    int count;
    float t[6][6];
};
struct NgagePoly {
    int count;
    float p[112][2];
};
// A QD key as a segment of an arc: between two lines out from a fan point (angles a0 to a1, radians), inside
// circle o, outside circle i, between xmin and ymin and ymax, mirrored to the left panel (x to 580-x) when mirror
// is set. A zero angle range or radius leaves that side out. cx, cy is the legend's centre, x0 to y1
// the area it covers.
struct NgageArc {
    int key;
    float cx, cy;
    int x0, y0, x1, y1;
    float fx, fy, a0, a1;
    float ox, oy, orad, ix, iy, irad;
    float xmin, ymin, ymax;
    bool mirror;
};
struct NgageLook {
    Rgb body, face, plate, groove, key, keyDark, ink, inkDark, game, call, end, disc;
    bool qd;
};
const NgageLook ngageLook{Rgb{178,176,170},Rgb{138,141,141},Rgb{189,185,178},Rgb{30,30,32},Rgb{214,209,201},
    Rgb{214,209,201},Rgb{34,34,36},Rgb{34,34,36},Rgb{196,104,44},Rgb{40,140,70},Rgb{190,52,40},Rgb{208,203,195},
    false};
const NgageLook ngageQdLook{Rgb{74,77,66},Rgb{212,213,206},Rgb{212,213,206},Rgb{28,29,34},Rgb{224,225,219},
    Rgb{48,49,55},Rgb{30,30,32},Rgb{226,228,226},Rgb{222,124,38},Rgb{80,120,60},Rgb{160,104,56},
    Rgb{214,216,212},true};

// Signed distance to a polygon of n points; negative inside.
float ngagePolygon(const float (*p)[2], int n, float x, float y) {
    float d=1e9f,sign=1;
    for(int i=0,j=n-1;i<n;j=i++) {
        const float* a=p[i];const float* b=p[j];
        d=std::min(d,segment(x,y,a[0],a[1],b[0],b[1]));
        const bool c0=y>=a[1],c1=y<b[1],c2=(b[0]-a[0])*(y-a[1])>(b[1]-a[1])*(x-a[0]);
        if((c0 && c1 && c2) || (!c0 && !c1 && !c2))sign=-sign;
    }
    return sign*d;
}

// ngagePolygon sped up with a grid of square cells over an area: each cell keeps the edges that can be
// nearest to some point in it, nearest its centre first, and either whether it is inside (clear of the
// outline) or the edges that cross its rows (the only ones the inside test can count). Gives exactly
// ngagePolygon's values, except that with deep set a point more than deep units inside may get any value
// below -deep, for uses that come out the same for every such value. Points off the grid fall back to
// ngagePolygon. Built once per polygon, area and depth, per thread.
class NgageField {
 public:
    static const NgageField& get(const float (*p)[2], int n, float x0, float y0, float x1, float y1,
                                 float deep=0) {
        thread_local std::vector<std::unique_ptr<NgageField>> cache;
        for(const auto& f:cache)
            if(f->n==n && f->x0==x0 && f->y0==y0 && f->x1==x1 && f->y1==y1 && f->deep==deep &&
               std::equal(f->points.begin(),f->points.end(),&p[0][0]))return *f;
        if(cache.size()>=16)cache.erase(cache.begin());
        cache.emplace_back(new NgageField(p,n,x0,y0,x1,y1,deep));
        return *cache.back();
    }
    float operator()(float x, float y) const {
        const float fx=(x-x0)/cell,fy=(y-y0)/cell;
        if(!(fx>=0 && fy>=0 && fx<cols && fy<rows))return ngagePolygon(poly(),n,x,y);
        const int c=int(fy)*cols+int(fx);
        if(depth[c]<0)return depth[c];
        // An edge whose distance from the centre less half a diagonal is already past the nearest so far
        // can't be nearer, nor can any after it.
        float d=1e9f;
        for(int k=start[c];k<start[c+1];++k) {
            if(near[k]>d)break;
            const int i=edges[k],j=i ? i-1 : n-1;
            d=std::min(d,segment(x,y,points[2*i],points[2*i+1],points[2*j],points[2*j+1]));
        }
        if(inside[c])return inside[c]*d;
        float sign=1;
        for(int k=rowStart[c];k<rowStart[c+1];++k) {
            const int i=rowEdges[k],j=i ? i-1 : n-1;
            const float* a=&points[2*i];const float* b=&points[2*j];
            const bool c0=y>=a[1],c1=y<b[1],c2=(b[0]-a[0])*(y-a[1])>(b[1]-a[1])*(x-a[0]);
            if((c0 && c1 && c2) || (!c0 && !c1 && !c2))sign=-sign;
        }
        return sign*d;
    }

 private:
    // Cell size in units, and slack for rounding in the bounds below.
    static constexpr float cell=4,slack=0.5f;
    NgageField(const float (*p)[2], int n, float x0, float y0, float x1, float y1, float deep)
        : n(n), x0(x0), y0(y0), x1(x1), y1(y1), deep(deep), points(&p[0][0],&p[0][0]+2*n),
          cols(std::max(1,int(std::ceil((x1-x0)/cell)))), rows(std::max(1,int(std::ceil((y1-y0)/cell)))) {
        // A point in a cell is at most half a diagonal from its centre, so its nearest edge is within a
        // diagonal of the nearest edge to the centre.
        const float half=cell*0.70711f;
        std::vector<float> dc(n);
        std::vector<int> order(n);
        start.reserve(size_t(cols)*rows+1);
        rowStart.reserve(size_t(cols)*rows+1);
        inside.resize(size_t(cols)*rows);
        depth.resize(size_t(cols)*rows);
        for(int r=0;r<rows;++r)for(int q=0;q<cols;++q) {
            const float cx=x0+(q+0.5f)*cell,cy=y0+(r+0.5f)*cell;
            float best=1e9f;
            for(int i=0;i<n;++i) {
                const int j=i ? i-1 : n-1;
                dc[i]=segment(cx,cy,p[i][0],p[i][1],p[j][0],p[j][1]);
                best=std::min(best,dc[i]);
                order[i]=i;
            }
            std::sort(order.begin(),order.end(),[&](int a,int b) {return dc[a]<dc[b];});
            start.push_back(int(edges.size()));
            for(int i:order)if(dc[i]<=best+2*half+slack) {edges.push_back(i);near.push_back(dc[i]-half-slack);}
            const bool clear=best>half+slack;
            inside[size_t(r)*cols+q]=clear ? (ngagePolygon(p,n,cx,cy)<0 ? -1 : 1) : 0;
            // Every point in the cell is at least this far inside.
            const float least=best-half-slack;
            if(deep>0 && inside[size_t(r)*cols+q]<0 && least>deep)depth[size_t(r)*cols+q]=-least;
            rowStart.push_back(int(rowEdges.size()));
            if(!clear)for(int i=0;i<n;++i) {
                const int j=i ? i-1 : n-1;
                const float lo=std::min(p[i][1],p[j][1]),hi=std::max(p[i][1],p[j][1]);
                if(lo<=cy+cell*0.5f+slack && hi>=cy-cell*0.5f-slack)rowEdges.push_back(i);
            }
        }
        start.push_back(int(edges.size()));
        rowStart.push_back(int(rowEdges.size()));
    }
    const float (*poly() const)[2] {return reinterpret_cast<const float (*)[2]>(points.data());}
    int n;
    float x0, y0, x1, y1, deep;
    std::vector<float> points;
    int cols, rows;
    std::vector<int> start, edges, rowStart, rowEdges;
    std::vector<float> near, depth;
    std::vector<signed char> inside;
};

// The last value of a distance function, for a fill's colour asking again at the pixel its cover just did.
template <class F>
struct NgageLast {
    F f;
    float lx=std::nanf(""),ly=0,v=0;
    float operator()(float x, float y) {
        if(x!=lx || y!=ly) {lx=x;ly=y;v=f(x,y);}
        return v;
    }
};
template <class F>
NgageLast<F> ngageLast(F f) {return NgageLast<F>{f};}

const NgageKey ngageKeys[]={
    {0,216.9,38.1,163,15,271,61,1,{{1,216.9,38.2,59.4,21.2,0.2182},{0,0,0,0,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0},
        {0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {1,363.1,38.1,309,15,417,61,1,{{1,363.1,38.2,59.4,21.2,-0.2182},{0,0,0,0,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0},
        {0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {2,240.3,382,207,356,279,414,3,{{0,-0.08305,-0.9965,373.5,0,0},{1,210.6,382.7,71.5,32.9,-0.08727},
        {0,-0.9912,0.1327,156.2,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {3,339.7,382,301,356,373,414,3,{{0,0.08305,-0.9965,325.3,0,0},{1,369.4,382.7,71.5,32.9,0.08727},
        {0,0.9912,0.1327,-418.7,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {4,224.7,266.9,184,242,275,300,4,{{0,-0.08854,-0.9961,260.4,0,0},{1,-18.2,-404.9,740,740,0},
        {0,-0.9934,0.1146,152.6,0,0},{1,194.7,269.8,84.8,32.9,-0.1396},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {5,179.6,387.6,143,359,211,415,3,{{0,-0.08305,-0.9965,373.5,0,0},{1,210.6,382.7,71.5,32.9,-0.08727},
        {0,0.9912,-0.1327,-156.2,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {6,400.4,387.6,369,359,437,415,3,{{0,0.08305,-0.9965,325.3,0,0},{1,369.4,382.7,71.5,32.9,0.08727},
        {0,-0.9912,-0.1327,418.7,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {7,70.7,291.4,26,254,111,331,4,{{0,-0.08854,-0.9961,260.4,0,0},{1,-18.2,-404.9,740,740,0},
        {0,-0.9688,0.248,-41.7,0,0},{0,0.9939,-0.1104,-76.8,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {8,146.3,282.1,107,247,187,321,4,{{0,-0.08854,-0.9961,260.4,0,0},{1,-18.2,-404.9,740,740,0},
        {0,-0.9939,0.1104,76.8,0,0},{0,0.9934,-0.1146,-152.6,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {14,355.1,98.2,318,78,389,116,3,{{0,0.02,0.9998,-124.8,0,0},{1,58.1,207,345.5,345.5,0},{1,380,98.6,67.3,22.3,0},
        {0,0,0,0,0,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {15,417.2,87.4,375,58,460,116,4,{{0,-0.05989,-0.9982,82.3,0,0},{0,0.02,0.9998,-124.8,0,0},
        {2,58.1,207,345.5,345.5,0},{1,157.7,211.3,319.9,319.9,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {16,488.5,84.9,442,54,536,114,4,{{0,-0.05989,-0.9982,82.3,0,0},{0,0.02,0.9998,-124.8,0,0},
        {2,157.7,211.3,319.9,319.9,0},{1,292.7,208.9,264.6,264.6,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {17,365.4,160.1,320,132,402,187,4,{{0,-0.02,-0.9998,124.8,0,0},{0,-0,1,-194,0,0},{1,58.1,207,345.5,345.5,0},
        {1,400.2,159.5,84.8,28.6,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {18,435.6,155.4,395,117,476,193,4,{{0,-0.02,-0.9998,124.8,0,0},{0,-0,1,-194,0,0},{2,58.1,207,345.5,345.5,0},
        {1,157.7,211.3,319.9,319.9,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {19,511.4,154.6,466,115,555,193,4,{{0,-0.02,-0.9998,124.8,0,0},{0,-0,1,-194,0,0},{2,157.7,211.3,319.9,319.9,0},
        {1,292.7,208.9,264.6,264.6,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {20,367.4,230.8,322,201,403,261,4,{{0,0,-1,194,0,0},{0,-0,1,-268.7,0,0},{1,58.1,207,345.5,345.5,0},
        {1,397.5,231.1,79.5,30.7,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {21,439.2,231.5,400,195,477,268,4,{{0,0,-1,194,0,0},{0,-0,1,-268.7,0,0},{2,58.1,207,345.5,345.5,0},
        {1,157.7,211.3,319.9,319.9,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {22,515.9,231.4,475,195,556,268,4,{{0,0,-1,194,0,0},{0,-0,1,-268.7,0,0},{2,157.7,211.3,319.9,319.9,0},
        {1,292.7,208.9,264.6,264.6,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {23,360,295.3,320,271,396,323,4,{{0,0,-1,268.7,0,0},{0,-0.2095,0.9778,-240.6,0,0},{1,58.1,207,345.5,345.5,0},
        {1,392.2,296.3,76.9,29.2,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {24,428,302.2,385,270,470,340,4,{{0,0,-1,268.7,0,0},{0,-0.2095,0.9778,-240.6,0,0},{2,58.1,207,345.5,345.5,0},
        {1,157.7,211.3,319.9,319.9,0},{0,0,0,0,0,0},{0,0,0,0,0,0}}},
    {25,495.6,309.2,453,270,538,346,5,{{0,0,-1,268.7,0,0},{0,-0.2095,0.9778,-240.6,0,0},
        {2,157.7,211.3,319.9,319.9,0},{1,292.7,208.9,264.6,264.6,0},{1,469.1,306.9,74.2,41.3,0},{0,0,0,0,0,0}}},
};
const NgageArc qdArcs[]={
    {0,174.9,386.5,122,354,236,417,62.3,207.8,0.384,0.637,332.5,218.3,202.3,242.2,212.8,219.6,-10000,-10000,10000,true},
    {1,405.1,386.5,344,354,458,417,62.3,207.8,0.384,0.637,332.5,218.3,202.3,242.2,212.8,219.6,-10000,-10000,10000,false},
    {2,229,364,179,323,262,402,62.3,207.8,0.4102,0.6109,242.2,212.8,219.6,0,0,0,317.3,-10000,10000,true},
    {3,351,364,318,323,401,402,62.3,207.8,0.4102,0.6109,242.2,212.8,219.6,0,0,0,317.3,-10000,10000,false},
    {4,175.8,312.9,135,275,213,354,62.3,207.8,0.199,0.4102,242.2,212.8,219.6,62.3,207.8,327.9,-10000,-10000,10000,true},
    {5,402.2,42.5,358,20,440,65,62.3,207.8,-0.637,-0.384,332.5,218.3,202.3,242.2,212.8,219.6,-10000,-10000,10000,false},
    {6,347.5,54.5,318,19,394,92,62.3,207.8,-0.6109,-0.4102,242.2,212.8,219.6,0,0,0,317.3,-10000,10000,false},
    {13,251.4,243.3,223,215,280,272,0,0,0,0,251.4,243.3,29.7,0,0,0,-10000,-10000,10000,false},
    {14,347,119.5,318,81,381,153,62.3,207.8,-0.4102,-0.199,62.3,207.8,327.9,0,0,0,317.3,-10000,10000,false},
    {15,401.8,104.2,367,65,441,140,62.3,207.8,-0.4102,-0.199,242.2,212.8,219.6,62.3,207.8,327.9,-10000,-10000,10000,false},
    {16,459,96,413,56,507,134,62.3,207.8,-0.384,-0.1833,332.5,218.3,202.3,242.2,212.8,219.6,-10000,-10000,10000,false},
    {17,354,179.1,318,146,389,207,62.3,207.8,-0.199,0,62.3,207.8,327.9,0,0,0,317.3,-10000,10000,false},
    {18,423.3,172.7,386,133,460,207,62.3,207.8,-0.199,0,242.2,212.8,219.6,62.3,207.8,327.9,-10000,-10000,10000,false},
    {19,492.8,169.5,452,127,533,207,62.3,207.8,-0.1833,0,332.5,218.3,202.3,242.2,212.8,219.6,-10000,-10000,10000,false},
    {20,353.9,236.6,318,209,389,270,62.3,207.8,0,0.199,62.3,207.8,327.9,0,0,0,317.3,-10000,10000,false},
    {21,424.2,243.5,386,209,461,283,62.3,207.8,0,0.199,242.2,212.8,219.6,62.3,207.8,327.9,-10000,-10000,10000,false},
    {22,495.7,247.3,455,209,534,290,62.3,207.8,0,0.1833,332.5,218.3,202.3,242.2,212.8,219.6,-10000,-10000,10000,false},
    {23,347,296,318,262,381,334,62.3,207.8,0.199,0.4102,62.3,207.8,327.9,0,0,0,317.3,-10000,10000,false},
    {24,404.2,312.9,367,275,445,354,62.3,207.8,0.199,0.4102,242.2,212.8,219.6,62.3,207.8,327.9,-10000,-10000,10000,false},
    {25,467.4,323.4,419,283,516,367,62.3,207.8,0.1833,0.384,332.5,218.3,202.3,242.2,212.8,219.6,-10000,-10000,10000,false},
};
const NgagePoly ngageBodyLeft{112,{{343.1,-14.8},{319.5,-15},{291.3,-15.2},{262.4,-15.2},{237.1,-14.8},{217.9,-14.4},
    {202.2,-13.9},{185.9,-12.6},{165,-9.5},{135,-4.1},{99.1,3.2},{65.1,11.1},{40.4,18},{28.9,23.8},{26,29},
    {26.6,34.1},{26.1,39.2},{23.8,44.5},{21.9,49.8},{20.3,55.1},{18.7,60.4},{17.1,65.7},{15.6,71},{14.2,76.3},
    {12.9,81.6},{11.6,86.9},{10.4,92.2},{9.3,97.5},{8.1,102.8},{6.9,108.1},{5.7,113.4},{4.5,118.7},{3.3,124},
    {2.2,129.3},{1.2,134.6},{0.1,139.9},{-0.9,145.2},{-2,150.5},{-3.1,155.8},{-4.1,161.1},{-5.1,166.4},{-6.1,171.7},
    {-7.1,177},{-8,182.3},{-8.9,187.6},{-9.7,192.9},{-10.5,198.2},{-11.3,203.5},{-12,208.8},{-12.8,214.1},
    {-13.5,219.4},{-14.1,224.7},{-14.7,230},{-15.2,235.3},{-15.7,240.6},{-16.1,245.9},{-16.3,251.2},{-16.2,256.5},
    {-16,261.8},{-15.7,267.1},{-15.2,272.4},{-14.7,277.7},{-14.1,283},{-13.2,288.3},{-12,293.6},{-10.6,298.9},
    {-8.8,304.2},{-6.7,309.5},{-4.1,314.8},{-0.9,320.1},{2.7,325.4},{6.8,330.7},{11.3,336},{16.1,341.3},{21.4,346.6},
    {27,351.9},{33,357.2},{39.5,362.5},{46.4,367.8},{53.6,373.1},{61.1,378.4},{68.9,383.7},{77,389},{85.4,394.3},
    {94,399.6},{102.6,404.9},{111.3,410.2},{120.3,415.5},{130,420.8},{140.3,426.1},{151,431.4},{162.4,436.7},
    {174.5,442},{187.2,447.3},{200.5,452.6},{214.7,457.9},{230.2,463.2},{246.9,468.7},{264.7,474.3},{283.7,479.7},
    {303.9,484.4},{327.8,500.6},{354.6,524.4},{379.1,531.5},{396.1,497.7},{403.8,394.5},{405.1,242.2},{402,89.6},
    {396.1,-14.8},{387.8,-50.9},{376.2,-46.9},{361.3,-26.9}}};
const NgagePoly ngageBodyRight{112,{{235.9,-14.8},{258.6,-15},{285.5,-15.2},{314.1,-15.3},{341.9,-14.8},
    {368.9,-14.2},{396.2,-13.3},{422.9,-11.6},{448.4,-8.5},{473.8,-3.1},{499.1,3.8},{521.4,11.3},{538,18},
    {546.6,23.7},{549.2,29},{549.3,34},{550.2,39.2},{552.3,44.5},{554,49.8},{555.5,55.1},{557,60.4},{558.6,65.7},
    {560.1,71},{561.5,76.3},{562.9,81.6},{564.3,86.9},{565.6,92.2},{566.9,97.5},{568.2,102.8},{569.4,108.1},
    {570.6,113.4},{571.8,118.7},{573,124},{574.2,129.3},{575.4,134.6},{576.6,139.9},{577.7,145.2},{578.8,150.5},
    {579.9,155.8},{580.9,161.1},{582,166.4},{583,171.7},{584.1,177},{585.2,182.3},{586.2,187.6},{587.2,192.9},
    {588.2,198.2},{589.1,203.5},{589.9,208.8},{590.7,214.1},{591.4,219.4},{592,224.7},{592.6,230},{593.1,235.3},
    {593.6,240.6},{594,245.9},{594.2,251.2},{594.1,256.5},{594,261.8},{593.6,267.1},{593.1,272.4},{592.4,277.7},
    {591.5,283},{590.4,288.3},{588.9,293.6},{587,298.9},{584.8,304.2},{582.2,309.5},{579.3,314.8},{576.1,320.1},
    {572.5,325.4},{568.4,330.7},{563.9,336},{558.9,341.3},{553.3,346.6},{547.4,351.9},{541.1,357.2},{534.6,362.5},
    {527.8,367.8},{520.6,373.1},{513.1,378.4},{505.2,383.7},{496.9,389},{488.4,394.3},{479.7,399.6},{470.9,404.9},
    {462,410.2},{452.8,415.5},{443.1,420.8},{432.9,426.1},{422.2,431.4},{411,436.7},{399.1,442},{386.7,447.3},
    {373.7,452.6},{359.8,457.9},{344.5,463.2},{327.7,468.7},{309.5,474.3},{290.3,479.7},{270.3,484.4},{247.3,500.6},
    {222,524.4},{198.9,531.5},{182.9,497.7},{175.5,394.5},{174.1,242.2},{177.1,89.6},{182.9,-14.8},{191.2,-50.9},
    {202.7,-46.9},{217.7,-26.9}}};
const NgagePoly ngageFaceLeft{72,{{343.1,-56.2},{334.7,-96.6},{322.5,-93.6},{310,-72},{300.7,-56.2},{296,-49.5},
    {294,-39.9},{292.7,-29.2},{290.1,-19.1},{285.2,-10},{279.3,-1},{273.5,8.2},{268.9,18},{265.6,28.8},{263.2,40.4},
    {261.7,52},{260.9,63.1},{261.6,73.2},{263.4,82.8},{265.3,92.4},{266.2,102.8},{266.1,114.2},{265.4,126.2},
    {263.8,138.4},{260.9,150.5},{256.1,162.9},{249.7,175.7},{242.9,187.8},{237.1,198.2},{232.8,206.6},{229.3,213.5},
    {225.7,219.3},{221.2,224.7},{215,228.6},{207.9,231},{200.8,234.3},{194.7,240.6},{190,251.5},{186.2,265.5},
    {182.7,280.2},{178.8,293.6},{174.2,305},{169.3,315.5},{164.5,325.7},{160.2,336},{155.4,346.7},{150.1,357.6},
    {146.6,368.2},{147,378.4},{152.6,388.4},{162,398.3},{173.2,407.5},{184.1,415.5},{194.3,422.1},{204.9,427.4},
    {215.7,432.2},{226.5,436.7},{237.1,440.2},{247.7,442.7},{258.3,446.2},{268.9,452.6},{279.7,464.5},{290.7,480.1},
    {301.4,495.2},{311.3,505.6},{320.7,522.5},{329.8,544},{337.6,546.4},{343.1,505.6},{346.3,391.5},{347.7,224.7},
    {346.8,57.9}}};
const NgagePoly ngageFaceRight{56,{{235.9,-56.2},{244.1,-96.6},{256.1,-93.6},{268.5,-72},{278.3,-56.2},{284,-50.3},
    {287.7,-41.9},{290.6,-31.5},{294.2,-19.1},{298.8,-4.1},{303.8,13.4},{308.6,31.8},{312.7,49.8},{316.1,67},
    {318.9,84.3},{321.3,101.5},{323.3,118.7},{324.9,135.9},{326.1,153.2},{326.8,170.4},{327,187.6},{326.7,205.1},
    {325.9,222.7},{324.7,240},{323.3,256.5},{321.8,272.5},{319.9,288},{317.8,302.4},{315.4,314.8},{312.2,324.4},
    {308.6,331.7},{305,338.5},{302.1,346.6},{299.8,356.6},{297.8,367.5},{296.7,378.5},{296.8,389},{299.9,398.8},
    {305.1,408.2},{309.5,417.3},{310.1,426.1},{304.9,434.1},{296,441.4},{286.2,449},{278.3,457.9},{273.4,469.8},
    {270,483.8},{266.7,496.7},{262.4,505.6},{255.9,522.1},{248.1,543.7},{240.9,546.2},{235.9,505.6},{233,391.5},
    {231.6,224.7},{232.3,57.9}}};
const NgagePoly qdBodyLeft{28,{{393.4,-20.7},{308.6,-20.7},{234.4,-10.1},{121.5,11.1},{50,32.3},{20.3,53.5},{6,74.7},
    {-1.4,95.9},{-5.1,117.1},{-8.3,138.3},{-9.9,159.5},{-10.4,180.7},{-9.4,201.9},{-7.8,223.1},{-5.7,244.3},
    {-2,265.5},{2.8,286.7},{8.6,307.9},{16.6,329.1},{26.1,350.3},{38.8,371.5},{54.8,392.7},{76.5,413.9},
    {105.6,435.1},{145.4,456.3},{200.5,477.5},{281.6,498.7},{393.4,509.3}}};
const NgagePoly qdBodyRight{28,{{194.8,-20.7},{290.2,-20.7},{417.5,-10.1},{505.4,11.1},{554.2,32.3},{576.5,53.5},
    {587.6,74.7},{593.9,95.9},{597.1,117.1},{601.4,138.3},{601.9,159.5},{598.7,180.7},{597.1,201.9},{595,223.1},
    {592.4,244.3},{588.1,265.5},{582.8,286.7},{576.5,307.9},{568.5,329.1},{558.4,350.3},{544.7,371.5},{525.6,392.7},
    {499.6,413.9},{463.6,435.1},{411.6,456.3},{356,477.5},{307.2,498.7},{194.8,509.3}}};

// An NgageArc with the sines and cosines of its angles worked out once.
struct NgageArcTurns {
    const NgageArc& a;
    float s0, c0, s1, c1;
    explicit NgageArcTurns(const NgageArc& a)
        : a(a), s0(std::sin(a.a0)), c0(std::cos(a.a0)), s1(std::sin(a.a1)), c1(std::cos(a.a1)) {}
};
// Signed distance to an arc key with half a gap of 2.2 units taken off every side and corners rounded by 7,
// with len giving a vector's length.
template <class Len>
float ngageArcWith(const NgageArcTurns& k, float x, float y, Len len) {
    const NgageArc& a=k.a;
    if(a.mirror)x=580-x;
    constexpr float half=2.2f,round=7;
    float t[7];
    int n=0;
    if(a.a1>a.a0) {
        const float px=x-a.fx,py=y-a.fy;
        t[n++]=px*k.s0-py*k.c0;
        t[n++]=-px*k.s1+py*k.c1;
    }
    if(a.orad>0)t[n++]=len(x-a.ox,y-a.oy)-a.orad;
    if(a.irad>0)t[n++]=a.irad-len(x-a.ix,y-a.iy);
    if(a.xmin>-1000)t[n++]=a.xmin-x;
    if(a.ymin>-1000)t[n++]=a.ymin-y;
    if(a.ymax<1000)t[n++]=y-a.ymax;
    float m=-1e9f,s=0;
    for(int i=0;i<n;++i) {
        const float v=t[i]+half+round;
        m=std::max(m,v);s+=std::max(v,0.f)*std::max(v,0.f);
    }
    return std::min(m,0.f)+std::sqrt(s)-round;
}
struct NgageHypot {
    float operator()(float x, float y) const {return std::hypot(x,y);}
};
// A quicker length, within a few float steps of std::hypot.
struct NgageRoot {
    float operator()(float x, float y) const {return std::sqrt(x*x+y*y);}
};
float ngageArc(const NgageArcTurns& k, float x, float y) {return ngageArcWith(k,x,y,NgageHypot{});}
// A quick value never more than ngageArc's: the farthest of its sides less a little for rounding.
float ngageArcBelow(const NgageArcTurns& k, float x, float y) {
    const NgageArc& a=k.a;
    if(a.mirror)x=580-x;
    float m=-1e9f;
    if(a.a1>a.a0) {
        const float px=x-a.fx,py=y-a.fy;
        m=std::max(m,std::max(px*k.s0-py*k.c0,-px*k.s1+py*k.c1));
    }
    if(a.orad>0)m=std::max(m,std::sqrt((x-a.ox)*(x-a.ox)+(y-a.oy)*(y-a.oy))-a.orad);
    if(a.irad>0)m=std::max(m,a.irad-std::sqrt((x-a.ix)*(x-a.ix)+(y-a.iy)*(y-a.iy)));
    if(a.xmin>-1000)m=std::max(m,a.xmin-x);
    if(a.ymin>-1000)m=std::max(m,a.ymin-y);
    if(a.ymax<1000)m=std::max(m,y-a.ymax);
    return m+2.2f-0.05f;
}

// An NgageKey with the sines and cosines of its ellipses' turns worked out once.
struct NgageKeyTurns {
    const NgageKey& k;
    float c[6], s[6];
    explicit NgageKeyTurns(const NgageKey& k) : k(k) {
        for(int i=0;i<6;++i) {c[i]=std::cos(k.t[i][5]);s[i]=std::sin(k.t[i][5]);}
    }
};
// Signed distance to an N-Gage key with half a gap of 2 units taken off every side and corners rounded by 6,
// with len giving a vector's length.
template <class Len>
float ngageKeyShape(const NgageKeyTurns& kt, float x, float y, Len len) {
    const NgageKey& k=kt.k;
    constexpr float half=2,round=6;
    float m=-1e9f,s=0;
    for(int i=0;i<k.count;++i) {
        const float* t=k.t[i];
        float v;
        if(t[0]==0)v=t[1]*x+t[2]*y+t[3];
        else {
            const float c=kt.c[i],sn=kt.s[i],u=(x-t[1])*c+(y-t[2])*sn,w=-(x-t[1])*sn+(y-t[2])*c;
            v=(len(u/t[3],w/t[4])-1)*std::min(t[3],t[4]);
            if(t[0]==2)v=-v;
        }
        v+=half+round;
        m=std::max(m,v);s+=std::max(v,0.f)*std::max(v,0.f);
    }
    return std::min(m,0.f)+std::sqrt(s)-round;
}

void paintNgagePanel(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed, float x0, float x1,
                     float h) {
    const NgageLook& look=profile.style==DeviceControlStyle::ngageQd ? ngageQdLook : ngageLook;
    const bool right=x0>0;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto fill=[&](auto cover,auto colour) {canvas.paint(x0,0,x1,h,cover,colour);};
    // A fill kept to the panel and a box round its shape; m is how far past the shape the box reaches
    // besides the antialias edge and a unit of slack, so every pixel it leaves out has no cover.
    const float aa=0.5f/canvas.s+1;
    auto fillIn=[&](float bx0,float by0,float bx1,float by1,float m,auto cover,auto colour) {
        m+=aa;
        canvas.paint(std::max(x0,bx0-m),std::max(0.f,by0-m),std::min(x1,bx1+m),std::min(h,by1+m),cover,colour);
    };
    // The box round a polygon's points.
    auto extent=[](const float (*q)[2],int n) {
        std::array<float,4> r{1e9f,1e9f,-1e9f,-1e9f};
        for(int i=0;i<n;++i) {
            r[0]=std::min(r[0],q[i][0]);r[1]=std::min(r[1],q[i][1]);
            r[2]=std::max(r[2],q[i][0]);r[3]=std::max(r[3],q[i][1]);
        }
        return r;
    };
    auto ink=[&](float cx,float cy,float reach,Rgb c,auto distance) {
        canvas.paint(cx-reach,cy-reach,cx+reach,cy+reach,[&](float x,float y) {return canvas.edge(distance(x-cx,y-cy));},
                     [&](float,float,Rgb) {return c;});
    };
    // The same at k times the size its distance function is drawn at.
    auto inks=[&](float cx,float cy,float k,float reach,Rgb c,auto distance) {
        ink(cx,cy,reach*k,c,[&](float u,float v) {return distance(u/k,v/k)*k;});
    };
    auto solid=[&](Rgb c) {return [c](float,float,Rgb) {return c;};};
    fill([](float,float) {return 1.f;},solid(Rgb{0,0,0}));
    // The body, trimmed at the panel's outer edge, darkening a little into its outline.
    const NgagePoly& outline=look.qd ? (right ? qdBodyRight : qdBodyLeft) : (right ? ngageBodyRight : ngageBodyLeft);
    // Every use of the body's distance (its fill and the shapes trimmed by it) comes out the same anywhere
    // more than 16 units inside it.
    const NgageField& bodyField=NgageField::get(outline.p,outline.count,x0,0,x1,h,16);
    auto body=[&](float x,float y) {return bodyField(x,y);};
    {
        auto last=ngageLast(body);
        fill([&](float x,float y) {return canvas.edge(last(x,y));},[&](float x,float y,Rgb) {
            return look.body*(1-0.16f*clamp01(1+last(x,y)/10))+Rgb{3,3,3}*speckle(x,y);
        });
    }
    if(!look.qd) {
        // The grey face round the screen, dimpled in a honeycomb, with a dark seam where it meets the body.
        const NgagePoly& fp=right ? ngageFaceRight : ngageFaceLeft;
        // Like the body's, the face's and the recess's uses come out the same past 16 units inside.
        const NgageField& faceField=NgageField::get(fp.p,fp.count,x0,0,x1,h,16);
        const auto fb=extent(fp.p,fp.count);
        auto dimple=[](float x,float y) {
            constexpr float s=13,rh=s*0.866f;
            float best=1e9f;
            const float row=std::round(y/rh);
            for(float r=row-1;r<=row+1;++r) {
                const float off=(int(r)&1) ? s*0.5f : 0,cx=std::round((x-off)/s)*s+off,cy=r*rh;
                best=std::min(best,std::hypot(x-cx+1.5f,y-cy+1.5f));
            }
            return clamp01(1-best/(s*0.55f));
        };
        // The face is never less than its outline's distance, so a pixel the outline leaves uncovered is
        // skipped before the body is worked out.
        fillIn(fb[0],fb[1],fb[2],fb[3],0,[&](float x,float y) {
            const float f=faceField(x,y);
            return canvas.edge(f)<=0 ? 0.f : canvas.edge(std::max(f,body(x,y)+1.5f));
        },[&](float x,float y,Rgb) {
            const float t=dimple(x,y);
            return look.face*(0.86f+0.32f*t*t)+Rgb{3,3,3}*speckle(x,y);
        });
        fillIn(fb[0],fb[1],fb[2],fb[3],0.6f,[&](float x,float y) {
            const float f=faceField(x,y);
            return canvas.edge(f-0.6f)<=0 ? 0.f : canvas.edge(std::fabs(std::max(f,body(x,y)+1.5f))-0.6f)*0.7f;
        },solid(look.body*0.45f));
        if(!right) {
            // The lighter plate under the controller: a rounded square with its left side leaning in, run
            // smoothly into a round recess round the controller drawn out to a point towards the screen, with a
            // fine seam round it.
            SDL_Rect pad{0,0,0,0};
            for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==ngageKey(9))pad=profile.buttons[i].shape;
            const float pr=pad.w*0.5f+15,pcx=pad.x+pad.w*0.5f,pcy=pad.y+pad.w*0.5f;
            float tear[26][2];
            {
                const float tx=267.6f,ty=145.2f,th=std::atan2(ty-pcy,tx-pcx);
                const float a=std::acos(std::min(1.f,pr/std::hypot(tx-pcx,ty-pcy)));
                tear[0][0]=tx;tear[0][1]=ty;
                for(int i=0;i<25;++i) {
                    const float t=th+a+(6.2831853f-2*a)*i/24;
                    tear[i+1][0]=pcx+pr*std::cos(t);tear[i+1][1]=pcy+pr*std::sin(t);
                }
            }
            static const float square[4][2]={{63.6f,51.2f},{172.1f,53.9f},{171.f,210.f},{39.f,210.f}};
            // The plate is at least the nearer of the two shapes less a quarter of k, so it reaches 14 units
            // past the square and 8 past the recess's outline, and its seam 0.7 further.
            const auto sb=extent(square,4),tb=extent(tear,26);
            const std::array<float,4> pb{std::min(sb[0]-14,tb[0]-8),std::min(sb[1]-14,tb[1]-8),
                                         std::max(sb[2]+14,tb[2]+8),std::max(sb[3]+14,tb[3]+8)};
            const NgageField& tearField=NgageField::get(tear,26,pb[0]-2,pb[1]-2,pb[2]+2,pb[3]+2,16);
            // The two shapes run together, then trimmed by the body; a pixel the blend leaves uncovered is
            // skipped before the body is worked out.
            auto blend=[&](float x,float y) {
                const float a=ngagePolygon(square,4,x,y)-12,b=tearField(x,y)-6,k=8;
                const float t=clamp01(0.5f+0.5f*(b-a)/k);
                return b+(a-b)*t-k*t*(1-t);
            };
            fillIn(pb[0],pb[1],pb[2],pb[3],0,[&](float x,float y) {
                const float m=blend(x,y);
                return canvas.edge(m)<=0 ? 0.f : canvas.edge(std::max(m,body(x,y)+3));
            },[&](float x,float y,Rgb) {return look.plate+Rgb{2,2,2}*speckle(x,y);});
            fillIn(pb[0],pb[1],pb[2],pb[3],0.7f,[&](float x,float y) {
                const float m=blend(x,y);
                return canvas.edge(m-0.7f)<=0 ? 0.f : canvas.edge(std::fabs(std::max(m,body(x,y)+3))-0.7f)*0.8f;
            },solid(look.body*0.5f));
            // The recess's own edge, fainter.
            fillIn(tb[0],tb[1],tb[2],tb[3],6.6f,[&](float x,float y) {
                return canvas.edge(std::fabs(tearField(x,y)-6)-0.6f)*0.5f;
            },solid(look.body*0.6f));
        }
    } else if(!right) {
        // The light face inside the olive rim and a black arc sweeping round the controller from the top of the
        // screen to its foot. Both end short of the screen, rounded: a and b meeting in a round of radius r.
        auto meet=[](float a,float b,float r) {
            return std::min(-r,std::max(a,b))+std::hypot(std::max(r+a,0.f),std::max(r+b,0.f));
        };
        auto face=[&](float x,float y) {
            const float d=std::min(std::hypot(x-250.8f,y-214.7f)-197.2f,box(x,y,250.8f,17.5f,400,411.9f));
            return std::max(meet(d,x-287,24),body(x,y)+1);
        };
        // The face is no bigger than the circle and box it is cut from, and stops at x 287.
        {
            auto last=ngageLast(face);
            fillIn(53.6f,17.5f,287,411.9f,0,[&](float x,float y) {return canvas.edge(last(x,y));},[&](float x,float y,Rgb) {
                return look.face*(1-0.08f*clamp01(1+last(x,y)/4))+Rgb{2,2,2}*speckle(x,y);
            });
        }
        // The arc: the right keypad's middle column mirrored, its ends running in to the screen side, 4 units out
        // from the keys on it.
        const NgageArc mid{0,0,0,0,0,0,0,62.3f,207.8f,degrees(-35),degrees(35),242.2f,212.8f,219.6f,62.3f,207.8f,327.9f,
                           -1e4f,-1e4f,1e4f,true};
        const NgageArc top{0,0,0,0,0,0,0,62.3f,207.8f,degrees(-35),degrees(-23.5f),242.2f,212.8f,219.6f,0,0,0,317.3f,
                           -1e4f,1e4f,true};
        NgageArc foot=top;
        foot.a0=degrees(23.5f);foot.a1=degrees(35);
        const NgageArcTurns tm(mid),tt(top),tf(foot);
        // The band lies inside the face, so a pixel the arcs' quick values or the face leave uncovered is
        // skipped before the arcs are worked out.
        fillIn(53.6f,17.5f,287,411.9f,0,[&](float x,float y) {
            if(canvas.edge(std::min({ngageArcBelow(tm,x,y),ngageArcBelow(tt,x,y),ngageArcBelow(tf,x,y)})-4.2f)<=0)
                return 0.f;
            const float f=face(x,y)+2;
            if(canvas.edge(f)<=0)return 0.f;
            const float d=std::min({ngageArc(tm,x,y),ngageArc(tt,x,y),ngageArc(tf,x,y)})-4.2f;
            return canvas.edge(std::max(d,f));
        },[&](float x,float y,Rgb) {
            return look.groove+Rgb{4,4,5}*speckle(x,y);
        });
    } else {
        // Right of the screen: a light strip in a black edge, the arc's bar along the foot into the right
        // selection key, black wells round the key columns.
        fillIn(289,27,330,393.8f,0,[&](float x,float y) {
            return canvas.edge(std::max(std::min(deviceRoundedDistance({289,27,30,347},14,x,y),
                                                 box(x,y,289,363.6f,330,393.8f)),body(x,y)+1));
        },solid(look.groove));
        // One black well round all three key columns, 4 units out from the keys.
        const NgageArc well{0,0,0,310,10,540,410,62.3f,207.8f,degrees(-36.5f),degrees(36.5f),332.5f,218.3f,202.3f,
                            0,0,0,317.3f,-1e4f,1e4f,false};
        const NgageArcTurns tw(well);
        canvas.paint(well.x0,well.y0,well.x1,well.y1,[&](float x,float y) {
            if(canvas.edge(ngageArcBelow(tw,x,y)-4.2f)<=0)return 0.f;
            return canvas.edge(ngageArc(tw,x,y)-4.2f);
        },solid(look.groove));
        const SDL_Rect strip{294,35,20,331};
        fillIn(294,35,314,366,0,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(strip,10,x,y));},
               [&](float x,float y,Rgb) {
            return look.face*(1-0.1f*clamp01(1+deviceRoundedDistance(strip,10,x,y)/5));
        });
    }
    // The controller, from the Up key's shape.
    SDL_Rect disc{0,0,0,0};
    for(size_t i=0;i<profile.count;++i)if(profile.buttons[i].key==ngageKey(9))disc=profile.buttons[i].shape;
    const float R=disc.w*0.5f,dcx=disc.x+R,dcy=disc.y+R;
    if(!right && R>0) {
        if(!look.qd) {
            // A round silver disc in a black groove, brushed, four orange arrows and a dash where it presses in.
            fillIn(dcx-R,dcy-R,dcx+R,dcy+R,4,[&](float x,float y) {return canvas.edge(std::hypot(x-dcx,y-dcy)-R-4);},
                   solid(look.groove));
            fillIn(dcx-R,dcy-R,dcx+R,dcy+R,0,[&](float x,float y) {return canvas.edge(std::hypot(x-dcx,y-dcy)-R);},
                   [&](float x,float y,Rgb) {
                const float t=std::hypot(x-dcx,y-dcy)/R,a=std::atan2(y-dcy,x-dcx);
                return look.disc*(1.04f-0.1f*t*t)+Rgb{8,8,8}*std::cos(2*a)*t;
            });
        } else {
            // A clear dome showing the face and arc through it, a clear cross on it with orange dots.
            fillIn(dcx-R,dcy-R,dcx+R,dcy+R,0,[&](float x,float y) {return canvas.edge(std::hypot(x-dcx,y-dcy)-R);},
                   [&](float x,float y,Rgb p) {
                return mix(p,Rgb{170,174,172},0.35f+0.25f*std::hypot(x-dcx,y-dcy)/R);
            });
            fillIn(dcx-R,dcy-R,dcx+R,dcy+R,0,[&](float x,float y) {
                return canvas.edge(std::fabs(std::hypot(x-dcx,y-dcy)-R+1)-0.7f)*0.7f;
            },solid(Rgb{120,124,122}));
            auto cross=[&](float x,float y) {
                const float u=x-dcx,v=y-dcy,len=R*0.9f,half=R*0.34f;
                return std::min(box(u,v,-half+7,-len+7,half-7,len-7),box(u,v,-len+7,-half+7,len-7,half-7))-7;
            };
            // The cross stays inside 0.9 of the radius.
            fillIn(dcx-R,dcy-R,dcx+R,dcy+R,1.5f,[&](float x,float y) {return canvas.edge(cross(x,y)-1.5f);},
                   solid(Rgb{118,122,120}));
            fillIn(dcx-R,dcy-R,dcx+R,dcy+R,0,[&](float x,float y) {return canvas.edge(cross(x,y));},[&](float x,float y,Rgb) {
                return look.disc*(1.04f-0.12f*clamp01((y-dcy+R)/(2*R)))*(1-0.08f*clamp01(1+cross(x,y)/4));
            });
        }
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            const int n=int(b.key)-int(ngageKey(0));
            if(n<9 || n>13 || (n==13 && look.qd))continue;
            const SDL_Rect& r=b.bounds;
            const float kx=r.x+r.w*0.5f,ky=r.y+r.h*0.5f;
            // Held: the area that hits darkens, select's circle or a direction's quarter of the disc outside
            // the dead middle and select (deviceClusterKeyAt), the disc rocking that way.
            if(down(b.key)) {
                const float ox=float(n==11 ? -1 : n==12 ? 1 : 0),oy=float(n==9 ? -1 : n==10 ? 1 : 0);
                float inner=disc.w*deviceClusterMiddle;
                for(size_t j=0;j<profile.count;++j)
                    if(profile.buttons[j].key==ngageKey(13) && !look.qd)inner=profile.buttons[j].bounds.w*0.5f;
                auto area=[&](float x,float y) {
                    const float dx=x-dcx,dy=y-dcy,dist=std::hypot(dx,dy);
                    if(n==13)return dist-r.w*0.5f;
                    const float along=dx*ox+dy*oy,across=std::fabs(dx*oy-dy*ox);
                    return std::max({(across-along)*0.7071f,-along,dist-R,inner-dist});
                };
                fillIn(dcx-R,dcy-R,dcx+R,dcy+R,std::max(0.f,r.w*0.5f-R),[&](float x,float y) {return canvas.edge(area(x,y));},[&](float x,float y,Rgb p) {
                    return p*(1-0.2f*clamp01(0.4f-area(x,y)/8));
                });
            }
            if(n==13) {
                inks(kx,ky,1.6f,10,look.game,[&](float u,float v) {return segment(u,v,-3.5f,0,3.5f,0)-1.4f;});
                continue;
            }
            // Each mark sits at the outer end of its quarter: an arrow pointing out, or the QD's dot.
            const float ux=float(n==11 ? -1 : n==12 ? 1 : 0),uy=float(n==9 ? -1 : n==10 ? 1 : 0);
            const float ax=dcx+ux*R*(look.qd ? 0.62f : 0.76f),ay=dcy+uy*R*(look.qd ? 0.62f : 0.76f);
            if(look.qd)ink(ax,ay,10,look.game,[&](float u,float v) {return std::hypot(u,v)-R*0.11f;});
            else inks(ax,ay,1.5f,9,look.game,[&](float u,float v) {
                const std::array<std::array<float,2>,3> tri{{{ux*3.6f,uy*3.6f},{-ux*2.2f+uy*4.6f,-uy*2.2f+ux*4.6f},
                                                             {-ux*2.2f-uy*4.6f,-uy*2.2f-ux*4.6f}}};
                return polygon(u,v,tri);
            });
        }
    }
    // The keys in this panel, each in its traced shape.
    const float g=look.qd ? 1.3f : 1.5f;
    // Each key's distance at each pixel round it, worked out once for all its fills: one slot per pixel,
    // tagged with the key and the point it holds.
    struct Slot {float x, y, v; int key;};
    std::vector<Slot> memo;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        const SDL_Rect& r=b.bounds;
        if(r.x<x0 || r.x>=x1)continue;
        const int n=int(b.key)-int(ngageKey(0));
        const NgageKey* s=nullptr;
        const NgageArc* ak=nullptr;
        if(look.qd) {
            for(const auto& q:qdArcs)if(q.key==n)ak=&q;
        } else {
            for(const auto& q:ngageKeys)if(q.key==n)s=&q;
        }
        if(!s && !ak)continue;
        const int digit=n-14;
        const bool dark=look.qd && (n==2 || n==3 || n==4 || n==6 || (digit>=0 && digit%3==1));
        const bool held=down(b.key);
        const float bx0=float(ak ? ak->x0 : s->x0),by0=float(ak ? ak->y0 : s->y0);
        const float bx1=float(ak ? ak->x1 : s->x1),by1=float(ak ? ak->y1 : s->y1);
        const NgageArcTurns turns(ak ? *ak : qdArcs[0]);
        const NgageKeyTurns keyTurns(s ? *s : ngageKeys[0]);
        // The quick distance stands in where every use below comes out the same for it as for the exact one:
        // deep inside the key or well out in the groove past it, with 0.15 to spare for its rounding.
        const float inner=-(std::max(2.5f,1.45f+0.5f/canvas.s)+0.15f),outer=2.2f+0.5f/canvas.s+0.15f;
        auto shape=[&](float x,float y) {
            const float q=ak ? ngageArcWith(turns,x,y,NgageRoot{}) : ngageKeyShape(keyTurns,x,y,NgageRoot{});
            if(q<inner || q>outer)return q;
            return ak ? ngageArc(turns,x,y) : ngageKeyShape(keyTurns,x,y,NgageHypot{});
        };
        const float mx0=bx0-6,my0=by0-6;
        const int mcols=int(std::ceil((bx1-bx0+12)*canvas.s))+1,mrows=int(std::ceil((by1-by0+12)*canvas.s))+1;
        if(memo.size()<size_t(mcols)*mrows)memo.resize(size_t(mcols)*mrows,Slot{0,0,0,-1});
        auto d=[&](float x,float y) {
            // A wrong slot just misses, as each slot is checked against its point.
            const int ix=int((x-mx0)*canvas.s),iy=int((y-my0)*canvas.s);
            if(ix<0 || iy<0 || ix>=mcols || iy>=mrows)return shape(x,y);
            Slot& m=memo[size_t(iy)*mcols+ix];
            if(m.key!=int(i) || m.x!=x || m.y!=y)m=Slot{x,y,shape(x,y),int(i)};
            return m.v;
        };
        const float scx=ak ? ak->cx : s->cx,scy=ak ? ak->cy : s->cy;
        // A held key darkens only near its hit rectangle, so a slanted edge's tip past it stays as it is.
        auto heldAt=[&](float x,float y) {return held && box(x,y,r.x-5,r.y-5,r.x+r.w+5,r.y+r.h+5)<0;};
        canvas.paint(bx0-5,by0-5,bx1+5,by1+5,[&](float x,float y) {return canvas.edge(d(x,y)-2.2f);},
                     solid(look.groove));
        const Rgb base=dark ? look.keyDark : look.key;
        canvas.paint(bx0-2,by0-2,bx1+2,by1+2,[&](float x,float y) {return canvas.edge(d(x,y));},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-by0)/(by1-by0));
            Rgb c=base*(1.05f-0.1f*t);
            c=mix(c*0.8f,c,clamp01(-d(x,y)/2.5f));
            return heldAt(x,y) ? c*0.8f : c;
        });
        // A fine highlight inside the top edge, none below the legend's centre.
        canvas.paint(bx0-2,by0-2,bx1+2,std::min(by1+2,scy),[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)+1.1f)-0.35f)*0.5f*clamp01((scy-y)/((by1-by0)*0.5f));
        },solid(dark ? Rgb{120,122,128} : Rgb{250,250,248}));
        const Rgb c0=dark ? look.inkDark : look.ink;
        const float cx=scx,cy=scy;
        auto inkAt=[&](Rgb c) {return [&,c](float x,float y,Rgb) {return heldAt(x,y) ? c*0.8f : c;};};
        auto mark=[&](float k,float reach,auto distance) {
            canvas.paint(cx-reach*k,cy-reach*k,cx+reach*k,cy+reach*k,[&](float x,float y) {
                return canvas.edge(distance((x-cx)/k,(y-cy)/k)*k);
            },inkAt(c0));
        };
        auto text=[&](const char* t,float x,float y,float size,float weight,Rgb colour) {
            const float w=tg50TextWidth(t,size);
            canvas.paint(x-w*0.5f-2,y-2,x+w*0.5f+2,y+8*size+2,[&](float px,float py) {
                return canvas.edge(tg50TextDistance(t,px-x,py-y,size)-weight);
            },inkAt(colour));
        };
        switch(n) {
            case 0: case 1: {
                // A handset lying flat, ear and mouth cups down: green for Call, red for End (copper on the QD).
                const Rgb hc=n ? look.end : look.call;
                canvas.paint(cx-13*g,cy-13*g,cx+13*g,cy+13*g,[&](float x,float y) {
                    const float u=(x-cx)/g,v=(y-cy)/g;
                    const float a=arc(u,v,0,5,8.5f,degrees(205),degrees(335))-1.5f;
                    const float l=segment(u,v,-7.7f,1.4f,-8.6f,4.6f)-2.1f,rr=segment(u,v,7.7f,1.4f,8.6f,4.6f)-2.1f;
                    return canvas.edge(std::min({a,l,rr})*g);
                },inkAt(hc));
                break;
            }
            case 2: case 3:
                // The selection keys: a slanted wedge thickening to the right.
                mark(g*0.9f,13,[&](float u,float v) {
                    const std::array<std::array<float,2>,3> w{{{-10,4},{10,-4.5f},{10,0}}};
                    return polygon(u,v,w)-0.3f;
                });
                break;
            case 4:
                // Menu: a small ring over a hook.
                mark(g,12,[&](float u,float v) {
                    return std::min(ring(u,v,2.6f,-4.2f,2.4f)-1.f,arc(u,v,-0.6f,2.6f,4.8f,degrees(70),degrees(290))-1.3f);
                });
                break;
            case 5: text("C",cx,cy-6.6f,2.2f,1.2f,c0);break;
            case 6:
                // Edit: a pencil pointing down to the left.
                mark(g*0.9f,13,[&](float u,float v) {
                    const float k=0.866f,sn=0.5f,pu=-(u*k+v*sn),pv=-u*sn+v*k;
                    const std::array<std::array<float,2>,3> tip{{{5,-2.6f},{9.5f,0},{5,2.6f}}};
                    return std::min(std::fabs(box(pu,pv,-8,-2.6f,5,2.6f)),std::fabs(polygon(pu,pv,tip)))-0.75f;
                });
                break;
            case 7:
                mark(g,12,[&](float u,float v) {return iconDistance(DeviceControlIcon::music,u,v)-0.7f;});
                break;
            case 8:
                // Radio: a box with a round speaker and a dial, its aerial up to the left.
                mark(g*0.95f,13,[&](float u,float v) {
                    const float dd=std::fabs(box(u,v,-7.5f,-3,7.5f,6.5f))-0.8f;
                    return std::min({dd,ring(u,v,-3,1.8f,2.4f)-0.8f,box(u,v,1.5f,-0.2f,5,1.2f),
                                     segment(u,v,-4,-3,1.5f,-9)-0.8f});
                });
                break;
            case 13:
                // The QD's OK key: a tick.
                mark(g*1.2f,12,[&](float u,float v) {
                    return std::min(segment(u,v,-5,0,-1.5f,4.5f),segment(u,v,-1.5f,4.5f,6,-6))-1.2f;
                });
                break;
            default: {
                static const char* const letters[12]={"oo","abc","def","ghi","jkl","mno","pqrs","tuv","wxyz","+","",""};
                const bool game=digit==4 || digit==6;
                const Rgb dc=game ? look.game : c0;
                const char* small=letters[digit];
                if(look.qd) {
                    text(b.label,cx,cy-(*small ? 13.f : 7.5f),2.5f,1.3f,dc);
                    if(*small)text(small,cx,cy+5,1.3f,0.7f,dc);
                } else {
                    const float dw=tg50TextWidth(b.label,2.6f),sw=*small ? tg50TextWidth(small,1.35f)+4 : 0;
                    const float tx=cx-(dw+sw)*0.5f;
                    text(b.label,tx+dw*0.5f,cy-7.8f,2.6f,1.4f,dc);
                    if(*small)text(small,tx+dw+4+(sw-4)*0.5f,cy-2.4f,1.35f,0.75f,dc);
                    // The N-Gage's game keys have a thin orange ring round their print.
                    if(game)canvas.paint(cx-30,cy-30,cx+30,cy+30,[&](float x,float y) {
                        return canvas.edge(std::fabs(std::hypot((x-cx)*0.78f,y-cy)-19)-0.5f)*clamp01(-d(x,y)/2);
                    },inkAt(dc));
                }
            }
        }
    }
}

// IBM WorkPad z50: black body, charcoal keys with white print, Alt and the arrows' Fn words in
// green; the TrackPoint's red cap and red stripes on its buttons.
const ClamLegend z50Legends[77]={
    {"Esc",""}, {"A1",""}, {"A2",""}, {"A3",""}, {"A4",""}, {"A5",""}, {"A6",""}, {"A7",""}, {"A8",""}, {"A9",""},
    {"A10",""}, {"A11",""}, {"A12",""}, {"NumLk",""}, {"Delete",""}, {"1","!"}, {"2","@"}, {"3","#"}, {"4","$"},
    {"5","%"}, {"6","^"}, {"7","&"}, {"8","*"}, {"9","("}, {"0",")"}, {"-","_"}, {"=","+"},
    {"Back","",CM::backspace}, {"`","~"}, {"Q",""}, {"W",""}, {"E",""}, {"R",""}, {"T",""}, {"Y",""}, {"U",""},
    {"I",""}, {"O",""}, {"P",""}, {"[","{"}, {"]","}"}, {"\\","|"}, {"Tab",""}, {"A",""}, {"S",""}, {"D",""},
    {"F",""}, {"G",""}, {"H",""}, {"J",""}, {"K",""}, {"L",""}, {";",":"}, {"'","\""}, {"Enter","",CM::enter},
    {"Shift","",CM::shift}, {"Z",""}, {"X",""}, {"C",""}, {"V",""}, {"B",""}, {"N",""}, {"M",""}, {",","<"},
    {".",">"}, {"/","?"}, {"Shift","Caps Lock",CM::shift}, {"Ctrl",""}, {"","",CM::window},
    {"Alt","",CM::none,CI::alt}, {"",""}, {"Alt","",CM::none,CI::alt}, {"Ctrl",""}, {"Home","",CM::left,CI::fn},
    {"PgUp","",CM::up,CI::fn}, {"PgDn","",CM::down,CI::fn}, {"End","",CM::right,CI::fn},
};
const ClamKeyboardLook z50Look{Rgb{34,35,38},Rgb{38,39,42},Rgb{22,23,25},
    SilverKeyLook{Rgb{10,10,12},Rgb{70,72,76},Rgb{50,52,56},Rgb{8,8,10},Rgb{60,62,66},Rgb{232,234,236},Rgb{186,188,192},
                  0.9f,0.72f,0.08f},
    Rgb{110,190,110},Rgb{232,234,236},Rgb{110,190,110}};

void paintWorkPadZ50Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                             const DeviceControlView& view) {
    if(!view.keyboard)return;
    const int ox=(width-profile.width)/2;
    paintClamBase(canvas,profile,width,z50Look,5,24,28,282,180,Rgb{30,31,34});
    paintClamKeys(canvas,profile,ox,pressed,z50Legends,std::size(z50Legends),z50Look);
    // The TrackPoint's buttons: dark slabs in a shallow dish, each with a red stripe along its foot.
    const SDL_Rect dish{ox+190,284,164,34};
    canvas.paint(dish.x-2,dish.y-2,dish.x+dish.w+2,dish.y+dish.h+2,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(dish,16,x,y));
    },[&](float,float y,Rgb) {return z50Look.deck*(0.75f+0.3f*clamp01((y-dish.y)/dish.h));});
    for(size_t i=std::size(z50Legends);i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        SDL_Rect r=b.bounds;r.x+=ox;
        const bool held=(pressed&deviceKeyBit(b.key))!=0;
        paintSilverKey(canvas,r,3,held,b.icon,1,z50Look.key,false);
        const float sink=held ? 0.7f : 0;
        canvas.paint(r.x+4,r.y+r.h-7+sink,r.x+r.w-4,r.y+r.h-3+sink,[&](float x,float y) {
            return canvas.edge(std::max(std::fabs(y-(r.y+r.h-5+sink))-1.2f,std::fabs(x-(r.x+r.w*0.5f))-(r.w*0.5f-7)));
        },[&](float,float,Rgb) {return Rgb{214,58,44}*(held ? 0.75f : 1.f);});
    }
    // The TrackPoint's red cap where G, H and B meet.
    const auto& g=profile.buttons[47];
    const float cx=ox+g.bounds.x+g.bounds.w+2,cy=g.bounds.y+g.bounds.h+2;
    canvas.paint(cx-8,cy-8,cx+8,cy+8,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-6);},
                 [&](float x,float y,Rgb) {
        return mix(Rgb{240,70,60},Rgb{150,20,20},clamp01(std::hypot(x-cx+2,y-cy+2)/7));
    });
}

// Philips Velo 1: charcoal grey body, light warm grey oval keys with dark print, dark grey wide
// keys and arrows with white print; Fn words in blue.
const ClamLegend veloLegends[61]={
    {"esc",""}, {"1","!"}, {"2","@"}, {"3","#"}, {"4","$"}, {"5","%"}, {"6","^"}, {"7","&"}, {"8","*"}, {"9","("},
    {"0",")"}, {"-","_"}, {"","",CM::backspace}, {"`","~"}, {"Q",""}, {"W",""}, {"E",""}, {"R",""}, {"T",""},
    {"Y",""}, {"U",""}, {"I",""}, {"O",""}, {"P",""}, {"=","+"}, {"\\","|"}, {"enter","",CM::enter}, {"tab",""},
    {"A",""}, {"S",""}, {"D",""}, {"F",""}, {"G",""}, {"H",""}, {"J",""}, {"K",""}, {"L",""}, {";",":"}, {"'","\""},
    {"shift",""}, {"Z",""}, {"X",""}, {"C",""}, {"V",""}, {"B",""}, {"N",""}, {"M",""}, {",","<"}, {".",">"},
    {"/","?"}, {"PgUp","",CM::up,CI::fn}, {"shift","",CM::none,CI::fn}, {"ctrl",""}, {"fn","",CM::none,CI::fn},
    {"alt",""}, {"",""}, {"","",CM::window}, {"Home","",CM::left,CI::fn}, {"PgDn","",CM::down,CI::fn},
    {"End","",CM::right,CI::fn}, {"power",""},
};
const ClamKeyboardLook veloLook{Rgb{80,82,86},Rgb{76,78,82},Rgb{50,52,55},
    SilverKeyLook{Rgb{26,27,29},Rgb{176,172,166},Rgb{146,142,136},Rgb{8,8,10},Rgb{100,102,106},Rgb{40,40,42},Rgb{34,34,36},
                  0.9f,0.72f,0.12f},
    Rgb{80,130,210},Rgb{80,130,210},Rgb{80,130,210}};
const SilverKeyLook veloDarkKey{Rgb{24,25,27},Rgb{88,90,94},Rgb{66,68,72},Rgb{8,8,10},Rgb{100,102,106},Rgb{236,237,240},
                                Rgb{190,192,196},0.9f,0.72f,0.12f};
bool veloDark(size_t i) {
    constexpr size_t dark[]={0,12,26,27,39,50,51,52,54,55,57,58,59,60};
    return std::find(std::begin(dark),std::end(dark),i)!=std::end(dark);
}

void paintVelo1Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                        const DeviceControlView& view) {
    if(!view.keyboard)return;
    paintClamBase(canvas,profile,width,veloLook,4,18,46,216,0,veloLook.body);
    paintClamKeys(canvas,profile,(width-profile.width)/2,pressed,veloLegends,std::size(veloLegends),veloLook,
                  &veloDarkKey,veloDark);
}

// NEC MobilePro 450: slate blue-grey body, darker slate keys with white print, Fn words in cyan.
const ClamLegend mobilePro450Legends[61]={
    {"Esc",""}, {"1","!"}, {"2","@"}, {"3","#"}, {"4","$"}, {"5","%"}, {"6","^"}, {"7","&"}, {"8","*"}, {"9","("},
    {"0",")"}, {"-","_"}, {"Del","",CM::backspace}, {"`","~"}, {"Q",""}, {"W",""}, {"E",""}, {"R",""}, {"T",""},
    {"Y",""}, {"U",""}, {"I",""}, {"O",""}, {"P",""}, {"=","+"}, {"\\","|"}, {"Enter","",CM::enter}, {"Tab",""},
    {"A",""}, {"S",""}, {"D",""}, {"F",""}, {"G",""}, {"H",""}, {"J",""}, {"K",""}, {"L",""}, {";",":"}, {"'","\""},
    {"Shift",""}, {"Z",""}, {"X",""}, {"C",""}, {"V",""}, {"B",""}, {"N",""}, {"M",""}, {",","<"}, {".",">"},
    {"/","?"}, {"PgUp","",CM::up,CI::fn}, {"Shift","Caps"}, {"Ctrl",""}, {"","",CM::window}, {"Alt",""},
    {"Space",""}, {"[","{"}, {"]","}"}, {"Home","",CM::left,CI::fn}, {"PgDn","",CM::down,CI::fn},
    {"End","",CM::right,CI::fn},
};
const ClamKeyboardLook mobilePro450Look{Rgb{62,72,84},Rgb{60,70,82},Rgb{60,70,82},
    SilverKeyLook{Rgb{18,22,27},Rgb{60,68,80},Rgb{42,49,58},Rgb{8,8,10},Rgb{84,96,110},Rgb{234,237,240},Rgb{188,192,196},
                  0.9f,0.72f,0.08f},
    Rgb{40,170,220},Rgb{234,237,240},Rgb{234,237,240}};

void paintMobilePro450Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                               const DeviceControlView& view) {
    if(!view.keyboard)return;
    paintClamBase(canvas,profile,width,mobilePro450Look,4,22,28,194,0,mobilePro450Look.body);
    paintClamKeys(canvas,profile,(width-profile.width)/2,pressed,mobilePro450Legends,std::size(mobilePro450Legends),
                  mobilePro450Look);
}

// Casio Cassiopeia A-11: black body, dark grey oval keys with white print, Fn words in blue.
// The A-51: slate charcoal body, dark keys with white print, from a photo.
const ClamLegend casioA11Legends[66]={
    {"Esc",""}, {"1","!"}, {"2","@"}, {"3","#"}, {"4","$"}, {"5","%"}, {"6","^"}, {"7","&"}, {"8","*"}, {"9","("},
    {"0",")"}, {"-","_"}, {"=","+"}, {"BS","",CM::backspace}, {"Tab",""}, {"Q",""}, {"W",""}, {"E",""}, {"R",""},
    {"T",""}, {"Y",""}, {"U",""}, {"I",""}, {"O",""}, {"P",""}, {"[","{"}, {"]","}"}, {"\\","|"}, {"Caps",""},
    {"A",""}, {"S",""}, {"D",""}, {"F",""}, {"G",""}, {"H",""}, {"J",""}, {"K",""}, {"L",""}, {";",":"}, {"'","\""},
    {"Enter","",CM::enter}, {"Shift","",CM::shift}, {"Z",""}, {"X",""}, {"C",""}, {"V",""}, {"B",""}, {"N",""},
    {"M",""}, {",","<"}, {".",">"}, {"/","?"}, {"PgUp","",CM::up,CI::fn}, {"Shift",""}, {"Ctrl",""},
    {"Fn","",CM::none,CI::fn}, {"","",CM::window}, {"Alt",""}, {"",""}, {"`","~"}, {"Home","",CM::left,CI::fn},
    {"PgDn","",CM::down,CI::fn}, {"End","",CM::right,CI::fn}, {"I",""}, {"O",""}, {"","",CM::sunUp},
};
const ClamKeyboardLook casioA11Look{Rgb{34,35,37},Rgb{36,37,40},Rgb{26,27,29},
    SilverKeyLook{Rgb{10,10,12},Rgb{74,76,80},Rgb{52,54,58},Rgb{8,8,10},Rgb{60,62,66},Rgb{232,234,236},Rgb{186,188,192},
                  0.9f,0.72f,0.12f},
    Rgb{100,150,230},Rgb{232,234,236},Rgb{232,234,236}};
const ClamKeyboardLook casioA51Look{Rgb{90,91,99},Rgb{84,85,93},Rgb{44,45,50},
    SilverKeyLook{Rgb{20,20,24},Rgb{70,72,80},Rgb{54,56,63},Rgb{8,8,10},Rgb{62,64,71},Rgb{232,234,236},Rgb{186,188,192},
                  0.9f,0.72f,0.12f},
    Rgb{110,160,236},Rgb{232,234,236},Rgb{232,234,236}};

void paintCasioA11Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                           const DeviceControlView& view) {
    if(!view.keyboard)return;
    const auto& look=profile.style==DeviceControlStyle::casioA51 ? casioA51Look : casioA11Look;
    paintClamBase(canvas,profile,width,look,4,18,42,204,0,look.body);
    if(profile.style!=DeviceControlStyle::casioA51) {
        paintClamKeys(canvas,profile,(width-profile.width)/2,pressed,casioA11Legends,std::size(casioA11Legends),look);
        return;
    }
    // The A-51's power key carries the power mark, its Off key is blank.
    ClamLegend legends[std::size(casioA11Legends)];
    std::copy(std::begin(casioA11Legends),std::end(casioA11Legends),legends);
    legends[63]={"",""};
    legends[64]={"",""};
    const int ox=(width-profile.width)/2;
    paintClamKeys(canvas,profile,ox,pressed,legends,std::size(legends),look);
    const auto& b=profile.buttons[63];
    const bool held=(pressed&deviceKeyBit(b.key))!=0;
    const float cx=ox+b.bounds.x+b.bounds.w*0.5f,cy=b.bounds.y+b.bounds.h*0.5f+(held ? 0.7f : 0);
    canvas.paint(cx-7,cy-7,cx+7,cy+7,[&](float x,float y) {
        x-=cx;y-=cy;
        return canvas.edge(std::min(arc(x,y,0,0.5f,4.5f,degrees(-51),degrees(231)),segment(x,y,0,-5,0,0))-0.75f);
    },[&](float,float,Rgb) {return held ? look.key.inkHeld : look.key.ink;});
}

// Dell Axim X51v: the black glass face down to its rounded lower corners and the bulge round the
// five-way, on the satin silver body, whose sides roll away darker towards its outline. Round
// satin keys with printed icons sit in dark wells; the five-way is a wide satin pad in a dark
// recess with a chrome pill centre key holding a dark window.
void paintAximX51vControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const Rgb silver{198,200,204},glass{13,13,15};
    // The body: 113-unit lower corners from 51 units past each side of the LCD.
    const SDL_Rect bodyRect{ox-51,-300,profile.width+102,aximX51vBodyBottom+300};
    auto body=[&](float x,float y) {return deviceRoundedDistance(bodyRect,113,x,y);};
    // The face, with elliptical lower corners 75 across and 110 high, and the bulge round the
    // five-way's recess, joined with a smooth minimum.
    const float L=ox,R=ox+profile.width,B=aximX51vFaceBottom,rx=75,ry=110;
    auto faceOutline=[&](float x,float y) {
        const float cx=x<L+rx ? L+rx : x>R-rx ? R-rx : x,cy=B-ry;
        if(y<=cy || cx==x)return box(x,y,L,-80,R,B);
        const float dx=x-cx,dy=y-cy,e=ellipse(dx,dy,rx,ry);
        return dx*dx/(rx*rx)+dy*dy/(ry*ry)>1 ? e : -e;
    };
    const SDL_Rect n=shifted(profile.navigator);
    const SDL_Rect bulge{n.x-14,n.y-14,n.w+28,n.h+28};
    auto face=[&](float x,float y) {
        const float a=faceOutline(x,y),b=deviceRoundedDistance(bulge,profile.navigatorCorner+14,x,y),k=12;
        const float h=clamp01(0.5f+0.5f*(b-a)/k);
        return b+(a-b)*h-k*h*(1-h);
    };
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        // Lit a little from above, rolling away over the last 22 units to the outline.
        const float roll=clamp01(1+body(x,y)/22);
        Rgb c=mix(silver*1.03f,silver*0.93f,clamp01(y/H))+Rgb{2.5f,2.5f,2.5f}*speckle(x,y);
        c=c*(1-0.4f*std::pow(roll,2.f));
        // A faint lit line where the lower edge turns under.
        return mix(c,silver*1.05f,canvas.edge(std::fabs(body(x,y)+3)-0.7f)*0.3f);
    });
    // A dark seam round the face, then the glass with a soft lit rim along its lower edge.
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(face(x,y)-1.2f);},[](float,float,Rgb) {return Rgb{40,38,40};});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        return glass+Rgb{1,1,1}*speckle(x,y);
    });
    canvas.paint(0,10,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(face(x,y)+1.6f)-0.5f)*0.45f*clamp01((y-70)/50);
    },[](float,float,Rgb) {return Rgb{92,92,98};});
    // The LCD's lower edge.
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.f)*0.8f;},[](float,float,Rgb) {return Rgb{4,4,5};});

    const SilverKeyLook keys{Rgb{44,45,49},Rgb{214,215,219},Rgb{164,166,171},Rgb{12,12,13},Rgb{150,152,158},
                             Rgb{70,72,78},Rgb{62,64,70},3,0.68f,0.12f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        paintSilverKey(canvas,shifted(b.bounds),b.corner,down(b.key),b.icon,1.25f,keys);
    }

    // The five-way's recess: a dark ring with a lit lower lip.
    const float corner=profile.navigatorCorner,cx=n.x+n.w*0.5f,cy=n.y+n.h*0.5f;
    auto dn=[&](float x,float y) {return deviceRoundedDistance(n,corner,x,y);};
    const float x0=n.x-10,y0=n.y-10,x1=n.x+n.w+10,y1=n.y+n.h+12;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dn(x,y)-6);},
                 [&](float,float y,Rgb) {return mix(Rgb{30,30,34},Rgb{48,48,53},clamp01((y-n.y)/n.h));});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dn(x,y)-6.6f)-0.6f)*clamp01((y-cy)/(n.h*0.5f))*0.7f;
    },[](float,float,Rgb) {return Rgb{150,152,158};});
    // The pad: satin silver, lit from above and dished gently towards the centre key, darkening
    // into the recess; a held side sinks and darkens.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dn(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-n.y)/n.h),held=navigatorHeld(n,x,y,pressed);
        Rgb c=mix(Rgb{218,219,223},Rgb{160,162,167},std::pow(t,0.9f))+Rgb{2,2,2}*speckle(x,y);
        const float r=std::hypot((x-cx)/(n.w*0.5f),(y-cy)/(n.h*0.5f));
        c=c*(1-0.08f*std::exp(-std::pow((r-0.55f)/0.18f,2.f))*(0.7f-0.3f*clamp01((y-cy)/(n.h*0.3f)+0.5f)));
        c=mix(c*0.7f,c,clamp01(-dn(x,y)/3));
        return c*(1-0.3f*held);
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dn(x,y)+1.3f)-0.45f)*0.6f*clamp01((cy-y)/(n.h*0.4f))*(1-navigatorHeld(n,x,y,pressed));
    },[](float,float,Rgb) {return Rgb{250,251,253};});
    // The centre key: a chrome pill in a dark groove with a dark glass window along its middle.
    const SDL_Rect sel=shifted(profile.select);
    const bool held=down(keyIdSelect);
    const float sink=held ? 0.7f : 0,sr=sel.h*0.5f;
    auto ds=[&](float x,float y) {return deviceRoundedDistance(sel,sr,x,y);};
    canvas.paint(sel.x-4,sel.y-4,sel.x+sel.w+4,sel.y+sel.h+5,[&](float x,float y) {return canvas.edge(ds(x,y)-2);},
                 [](float,float,Rgb) {return Rgb{58,58,64};});
    canvas.paint(sel.x-4,sel.y-4,sel.x+sel.w+4,sel.y+sel.h+5,[&](float x,float y) {return canvas.edge(ds(x,y-sink));},
                 [&](float,float y,Rgb) {
        const float t=clamp01((y-sel.y-sink)/sel.h);
        Rgb c=t<0.3f ? mix(Rgb{246,247,250},Rgb{150,154,162},t/0.3f)
            : t<0.7f ? mix(Rgb{150,154,162},Rgb{96,100,108},(t-0.3f)/0.4f)
                     : mix(Rgb{96,100,108},Rgb{226,229,235},(t-0.7f)/0.3f);
        return held ? c*0.6f : c;
    });
    const SDL_Rect slot{sel.x+9,sel.y+9,sel.w-18,sel.h-18};
    auto dw=[&](float x,float y) {return deviceRoundedDistance(slot,slot.h*0.5f,x,y-sink);};
    canvas.paint(slot.x-2,slot.y-2,slot.x+slot.w+2,slot.y+slot.h+3,[&](float x,float y) {return canvas.edge(dw(x,y));},
                 [&](float x,float y,Rgb) {
        Rgb c=mix(Rgb{22,22,26},Rgb{58,60,66},clamp01((y-slot.y-sink)/slot.h));
        const float r=std::hypot((x-slot.x-slot.w*0.5f)/(slot.w*0.4f),(y-slot.y-sink-slot.h*0.3f)/(slot.h*0.25f));
        c=mix(c,Rgb{120,122,130},clamp01(1-r)*0.5f);
        return held ? c*0.7f : c;
    });
}

// HP iPAQ rx5915 in portrait: the satin silver face as one moulded piece, rolling away darker
// along the sides and the lower edge to rounded lower corners. The darker band down the left edge
// ends level with the screen's lower edge, so it isn't in the strip. Start and OK are thin upright
// chrome bars in dark slots with a four-square Start mark and a boxed X printed right of each,
// turned a quarter as the legends are printed for landscape. The five-way is a square chrome ring,
// convex and lit from above, round sloped facets stepping down to a square centre key in a dark
// groove. Below, the lower end face as a slim darker band with power and the four edge keys. The
// power mark lights amber (3) while charging and green (1) when full.
void paintRx5915Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                         uint8_t powerLamp) {
    const float W=width,H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const Rgb face{204,202,201},ink{84,82,86};
    // The front's outline with radius 40 lower corners, the face rolling away over its last 26
    // units; the body's own outline runs on to the strip's foot, and between them the lower end
    // face shows, the body colour darker.
    const float F=rx5915EndTop;
    auto front=[&](float x,float y) {return deviceRoundedDistance(SDL_Rect{ox,-80,profile.width,int(F)+80},40,x,y);};
    auto body=[&](float x,float y) {return deviceRoundedDistance(SDL_Rect{ox,-80,profile.width,int(H)+80},40,x,y);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    canvas.paint(0,F-42,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        // Rounded across its thickness: lit along the middle, darker at the seam and the foot.
        const float t=clamp01((y-F)/(H-F));
        Rgb c=face*(0.5f+0.16f*std::sin(3.14159f*std::pow(t,0.85f)))+Rgb{2,2,2}*speckle(x,y);
        return c*(1-0.3f*clamp01(1+body(x,y)/3));
    });
    canvas.paint(0,0,W,F+1,[&](float x,float y) {return canvas.edge(front(x,y));},[&](float x,float y,Rgb) {
        const float roll=clamp01(1+front(x,y)/26);
        Rgb c=mix(face*1.02f,face*0.95f,clamp01(y/F))+Rgb{2.5f,2.5f,2.5f}*speckle(x,y);
        // Rounding off: slowly at first, then quickly near the outline, with a faint lit line where
        // the lower edge turns under.
        c=c*(1-0.42f*std::pow(roll,2.2f));
        return mix(c,face*0.9f,canvas.edge(std::fabs(front(x,y)+2.2f)-0.6f)*0.35f*clamp01((y-F*0.6f)/(F*0.3f)));
    });
    // The seam where the face meets the end face.
    canvas.paint(0,F-42,W,F+3,[&](float x,float y) {
        return canvas.edge(std::fabs(front(x,y)-0.5f)-0.5f)*0.6f*canvas.edge(body(x,y)+0.5f);
    },[](float,float,Rgb) {return Rgb{52,50,52};});
    // The lower edge of the screen's glass and the lit lip of the face under it.
    canvas.paint(0,0,W,6,[&](float x,float y) {return canvas.edge(y-1.4f)*canvas.edge(body(x,y));},
                 [](float,float,Rgb) {return Rgb{56,54,56};});
    canvas.paint(0,0,W,6,[&](float x,float y) {return canvas.edge(std::fabs(y-2.6f)-0.7f)*0.75f*canvas.edge(body(x,y)+1);},
                 [](float,float,Rgb) {return Rgb{240,238,240};});

    // Start and OK: a chrome bar in a dark slot at the key's left, its mark printed right of it.
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b) || b.bounds.y>=rx5915EndTop)continue;
        const bool held=down(b.key);
        const float sink=held ? 0.8f : 0;
        const SDL_Rect bar{ox+b.bounds.x+(b.key==keyIdHome ? 4 : 3),b.bounds.y+3,12,b.bounds.h-6};
        const float corner=deviceButtonCorner(profile,b);
        const float x0=bar.x-4,y0=bar.y-4,x1=bar.x+bar.w+4,y1=bar.y+bar.h+5;
        auto ds=[&](float x,float y) {return deviceRoundedDistance(bar,corner,x,y);};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(ds(x,y)-1.4f)-0.6f)*0.7f;},
                     [&](float,float y,Rgb) {return mix(Rgb{150,148,150},Rgb{240,238,240},clamp01((y-bar.y)/bar.h));});
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(ds(x,y)-1.2f);},[](float,float,Rgb) {return Rgb{52,50,52};});
        auto dk=[&](float x,float y) {return deviceRoundedDistance(bar,corner,x,y-sink)+0.5f;};
        canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dk(x,y));},[&](float x,float y,Rgb) {
            // Rounded across: lit on its left, a darker band right of the middle, lit again at the edge.
            const float u=clamp01((x-bar.x)/bar.w),v=clamp01((y-bar.y-sink)/bar.h);
            Rgb c=u<0.45f ? mix(Rgb{252,252,254},Rgb{236,236,240},u/0.45f)
                : u<0.8f ? mix(Rgb{236,236,240},Rgb{168,168,174},(u-0.45f)/0.35f)
                         : mix(Rgb{168,168,174},Rgb{208,208,212},(u-0.8f)/0.2f);
            c=c*(1.03f-0.08f*v);
            c=mix(c*0.7f,c,clamp01(-dk(x,y)/1.5f));
            return held ? c*0.7f : c;
        });
        // The printed mark, centred on the bar's height. The legends are printed for landscape, so
        // in portrait each lies a quarter turn clockwise, its top towards the right: u and v are
        // the mark's own across and down.
        const float gx=bar.x+bar.w+(b.key==keyIdHome ? 18.f : 16.f),gy=bar.y+bar.h*0.5f;
        canvas.paint(gx-12,gy-12,gx+12,gy+12,[&](float x,float y) {
            const float u=y-gy,v=gx-x;
            if(b.key==keyIdHome) {
                // Start: four small squares in a 2x2 grid with even gaps.
                return canvas.edge(std::max(std::fabs(std::fabs(u)-4.8f)-3.8f,std::fabs(std::fabs(v)-4.8f)-3.8f));
            }
            // OK: a boxed X.
            const float frame=std::fabs(std::max(std::fabs(u),std::fabs(v))-8.4f)-0.95f;
            const float cross=std::min(segment(u,v,-4.4f,-4.4f,4.4f,4.4f),segment(u,v,-4.4f,4.4f,4.4f,-4.4f))-0.8f;
            return canvas.edge(std::min(frame,cross));
        },[&](float,float,Rgb) {return ink;});
    }

    // Five-way: outer seam, convex chrome ring, sloped facets, groove and centre key.
    SDL_Rect nav=profile.navigator,sel=profile.select;nav.x+=ox;sel.x+=ox;
    const float cx=nav.x+nav.w*0.5f,cy=nav.y+nav.h*0.5f;
    const float ringIn=34.5f,well=25.f;
    const SDL_Rect inner{int(cx-ringIn),int(cy-ringIn),int(2*ringIn),int(2*ringIn)};
    const SDL_Rect pit{int(cx-well),int(cy-well),int(2*well),int(2*well)};
    auto dOut=[&](float x,float y) {return deviceRoundedDistance(nav,profile.navigatorCorner,x,y);};
    auto dIn=[&](float x,float y) {return deviceRoundedDistance(inner,12,x,y);};
    auto dPit=[&](float x,float y) {return deviceRoundedDistance(pit,7,x,y);};
    const float x0=nav.x-5,y0=nav.y-4,x1=nav.x+nav.w+5,y1=nav.y+nav.h+6;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((3-dOut(x,y-2))/6)*0.35f;},
                 [](float,float,Rgb) {return Rgb{20,20,22};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(dOut(x,y)-1.2f)-0.6f)*0.7f;},
                 [&](float,float y,Rgb) {return mix(Rgb{150,148,150},Rgb{244,242,244},clamp01((y-nav.y)/nav.h));});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dOut(x,y));},[](float,float,Rgb) {return Rgb{38,37,40};});
    // The ring, from just inside the seam to the inner opening. Its normal tilts out on the outer
    // slope and in on the inner one; lit from above and a little left, through a mirror ramp.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dOut(x,y)+1.6f)*canvas.edge(-dIn(x,y));},
                 [&](float x,float y,Rgb) {
        const float a=-dOut(x,y)-1.6f,b=dIn(x,y),s=clamp01(a/std::max(0.01f,a+b));
        const float e=0.5f,gx=dOut(x+e,y)-dOut(x-e,y)+dIn(x+e,y)-dIn(x-e,y),gy=dOut(x,y+e)-dOut(x,y-e)+dIn(x,y+e)-dIn(x,y-e);
        const float g=std::max(0.001f,std::hypot(gx,gy)),tilt=(0.5f-s)*2;
        const float shade=(gx/g*-0.3f+gy/g*-0.95f)*tilt;
        const float t=clamp01(0.5f+0.6f*shade);
        Rgb c=t<0.3f ? mix(Rgb{46,46,52},Rgb{118,118,126},t/0.3f)
            : t<0.65f ? mix(Rgb{118,118,126},Rgb{196,196,202},(t-0.3f)/0.35f)
                      : mix(Rgb{196,196,202},Rgb{252,252,254},(t-0.65f)/0.35f);
        // A bright rolled crest round the middle of the ring.
        c=mix(c,Rgb{246,246,248},clamp01(1-std::fabs(s-0.42f)/0.08f)*0.45f*clamp01(0.6f-0.5f*gy/g));
        return c*(1-0.35f*navigatorHeld(nav,x,y,pressed));
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(dIn(x,y)+0.3f)-0.5f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{40,40,44};});
    // Four sloped facets down from the opening to the pit: the upper one lit, the lower one dark.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dIn(x,y)+0.8f)*canvas.edge(-dPit(x,y));},
                 [&](float x,float y,Rgb) {
        const float dx=x-cx,dy=y-cy;
        const float lit=std::fabs(dy)>=std::fabs(dx) ? (dy<0 ? 1.f : 0.f) : (dx<0 ? 0.72f : 0.38f);
        Rgb c=mix(Rgb{92,92,98},Rgb{226,226,230},lit);
        // Fine seams along the facets' diagonal joins.
        c=c*(1-0.25f*clamp01(1-std::fabs(std::fabs(dx)-std::fabs(dy))*0.7071f/0.8f));
        return c*(1-0.35f*navigatorHeld(nav,x,y,pressed));
    });
    // The centre key: a dark groove, then a square cap with a bevelled rim and a flat light top.
    const bool held=down(keyIdSelect);
    const float sink=held ? 0.8f : 0,sc=profile.selectCorner;
    auto dg=[&](float x,float y) {return deviceRoundedDistance(sel,sc,x,y);};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dPit(x,y));},[](float,float,Rgb) {return Rgb{58,58,64};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(dPit(x,y)+0.4f)-0.5f);},
                 [](float,float,Rgb) {return Rgb{30,30,34};});
    auto dc=[&](float x,float y) {return dg(x,y-sink)+0.4f;};
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dc(x,y));},[&](float x,float y,Rgb) {
        const float dx=x-cx,dy=y-cy-sink,rim=-dc(x,y);
        const float lit=std::fabs(dy)>=std::fabs(dx) ? (dy<0 ? 1.f : 0.1f) : (dx<0 ? 0.75f : 0.35f);
        const Rgb bevel=mix(Rgb{108,108,114},Rgb{246,246,248},lit);
        Rgb top=mix(Rgb{224,224,228},Rgb{188,188,194},clamp01((y-sel.y-sink)/sel.h));
        top=top+Rgb{18,18,18}*clamp01(1-std::hypot(dx+4,dy+6)/14);
        const Rgb c=mix(bevel,top,clamp01((rim-5)/1.2f));
        return held ? c*0.72f : c;
    });

    // The end face: five wide, low chrome slits lying along the band, each with its mark right of
    // it, the marks turned a quarter clockwise like the front's.
    const Rgb endInk{42,40,44};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.bounds.y<rx5915EndTop)continue;
        const bool held=down(b.key);
        const float cy=b.bounds.y+b.bounds.h*0.5f;
        const float sink=held ? 0.6f : 0;
        const SDL_Rect bar{ox+b.bounds.x+6,b.bounds.y+4,44,b.bounds.h-8};
        auto ds=[&](float x,float y) {return deviceRoundedDistance(bar,2.8f,x,y);};
        canvas.paint(bar.x-3,bar.y-3,bar.x+bar.w+3,bar.y+bar.h+3,[&](float x,float y) {return canvas.edge(ds(x,y)-1.1f);},
                     [](float,float,Rgb) {return Rgb{40,38,42};});
        canvas.paint(bar.x-3,bar.y-3,bar.x+bar.w+3,bar.y+bar.h+3,[&](float x,float y) {return canvas.edge(ds(x,y-sink)+0.3f);},
                     [&](float,float y,Rgb) {
            // Rounded across: lit along its top, darker below the middle.
            const float v=clamp01((y-sink-bar.y)/bar.h);
            const Rgb c=v<0.4f ? mix(Rgb{252,252,254},Rgb{224,224,228},v/0.4f) : mix(Rgb{224,224,228},Rgb{140,140,146},(v-0.4f)/0.6f);
            return held ? c*0.68f : c;
        });
        // The mark, 11 units across, right of the slit.
        const float gx=bar.x+bar.w+12.f,gy=cy;
        const bool lit=b.key==keyIdPower && powerLamp;
        const Rgb mark=!lit ? endInk : powerLamp==1 ? Rgb{80,232,110} : Rgb{255,170,40};
        if(lit)canvas.paint(gx-10,gy-7,gx+10,gy+7,[&](float x,float y) {return clamp01(1-std::hypot(x-gx,y-gy)/10)*0.6f;},
                            [&](float,float,Rgb) {return mark;});
        canvas.paint(gx-8,gy-8,gx+8,gy+8,[&](float x,float y) {
            const float u=(y-gy)*1.25f,v=(gx-x)*1.25f;
            float d=1e9f;
            auto line=[&](float ax,float ay,float bx,float by) {d=std::min(d,segment(u,v,ax,ay,bx,by));};
            switch(b.key) {
                case keyIdPower:
                    // Power: a ring open at the top with a stroke into the gap.
                    d=std::min(arc(u,v,0,0,4.6f,degrees(-50),degrees(230)),segment(u,v,0,-6,0,-1));
                    break;
                case keyIdHard4:
                    // Rotate: a turning arrow.
                    d=arc(u,v,0,0,5,degrees(-40),degrees(220));
                    line(5*std::cos(degrees(-40)),5*std::sin(degrees(-40)),6.6f,-5.2f);
                    line(5*std::cos(degrees(-40)),5*std::sin(degrees(-40)),1.4f,-4.2f);
                    break;
                case keyIdHard3:
                    // Media: a note.
                    d=std::hypot(u+2.6f,v-4)-2.1f;
                    line(-0.6f,4,-0.6f,-5.5f);line(-0.6f,-5.5f,4,-3.4f);
                    break;
                case keyIdHard2:
                    // Navigation: an arrowhead pointing up.
                    line(-5,5.5f,0,-6);line(0,-6,5,5.5f);line(5,5.5f,0,2.2f);line(0,2.2f,-5,5.5f);
                    break;
                default:
                    // QuickLaunch: a window with an arrow leaving its corner.
                    d=std::fabs(box(u,v,-5.5f,-1.5f,1.5f,5.5f));
                    line(-1,1,5.5f,-5.5f);line(5.5f,-5.5f,1.6f,-5.5f);line(5.5f,-5.5f,5.5f,-1.6f);
                    break;
            }
            return canvas.edge(d/1.25f-0.55f);
        },[&](float,float,Rgb) {return mark;});
    }
}

// What's printed on each h4350 keyboard key, in h4350Key order: the black face, the blue
// function character at its upper left, and a drawn mark.
enum class H4350Mark { none, del, enter, up, down, left, right, fn, start, today, accents };
struct H4350Legend { const char* face; const char* blue; H4350Mark mark; };
const H4350Legend h4350Legends[39]={
    {"Q","~",H4350Mark::none},{"W","@",H4350Mark::none},{"E","$",H4350Mark::none},{"R","%",H4350Mark::none},
    {"T","_",H4350Mark::none},{"Y","-",H4350Mark::none},{"U","1",H4350Mark::none},{"I","2",H4350Mark::none},
    {"O","3",H4350Mark::none},{"P","/",H4350Mark::none},
    {"A","(",H4350Mark::none},{"S",")",H4350Mark::none},{"D",":",H4350Mark::none},{"F","=",H4350Mark::none},
    {"G","",H4350Mark::up},{"H","+",H4350Mark::none},{"J","4",H4350Mark::none},{"K","5",H4350Mark::none},
    {"L","6",H4350Mark::none},{"","Del",H4350Mark::del},
    {"Shift","Lock",H4350Mark::none},{"Z","&",H4350Mark::none},{"X",";",H4350Mark::none},{"C","",H4350Mark::left},
    {"V","",H4350Mark::down},{"B","",H4350Mark::right},{"N","7",H4350Mark::none},{"M","8",H4350Mark::none},
    {"!","9",H4350Mark::none},{"","OK",H4350Mark::enter},
    {"","",H4350Mark::fn},{"Tab","",H4350Mark::none},{"","",H4350Mark::start},{"","",H4350Mark::today},
    {"","",H4350Mark::accents},{".","*",H4350Mark::none},{",","0",H4350Mark::none},{"?","#",H4350Mark::none},
    {"'","\"",H4350Mark::none}};

// iPAQ h4350: a thin band of the bluish silver face, then the recessed chrome tray holding the
// chrome app keys and the five-way in its own surround, which hangs below the tray. With the
// keyboard shown the navy deck runs full width from the tray's lower edge, under the app keys'
// lower halves, down to big rounded lower corners, with pale silver domed keys (the number keys
// a darker grey), black legends and blue function characters. Hidden, the deck goes: the tray
// closes under the keys and the silver face ends in small rounded corners. Everything above
// the deck's top is drawn the same either way.
void paintH4350Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                        const DeviceControlView& view) {
    const float H=view.keyboard ? profile.height : profile.height-profile.keyboardHeight;
    const float W=width,row=profile.height-profile.keyboardHeight;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float join=12,deckTop=50,inset=8;
    // The silver face, a little narrower than the deck, its lower corners rounded when it ends the strip.
    auto face=[&](float x,float y) {
        const SDL_Rect r{int(inset),-40,int(W-2*inset),int(H)+40};
        return view.keyboard ? box(x,y,inset,-40,W-inset,H) : deviceRoundedDistance(r,18,x,y);
    };
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return ipaqBackground;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(Rgb{206,214,230},Rgb{176,186,206},clamp01(y/row))+Rgb{5,5,5}*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.1f*t*t)*(1-0.3f*clamp01(1+face(x,y)/5));
    });
    // The lower edge of the screen's bezel.
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(y-1.6f);},[](float,float,Rgb) {return Rgb{64,68,78};});
    canvas.paint(0,0,W,8,[&](float,float y) {return canvas.edge(std::fabs(y-3.2f)-1.2f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{242,245,250};});

    // The navy deck, full width, its top straight across under the tray.
    auto deck=[&](float x,float y) {
        const SDL_Rect r{0,int(deckTop)-60,int(W),int(H-deckTop)+60};
        return std::max(deviceRoundedDistance(r,44,x,y),deckTop-y);
    };
    if(view.keyboard) {
        canvas.paint(0,deckTop-2,W,H,[&](float x,float y) {return canvas.edge(deck(x,y));},[&](float x,float y,Rgb) {
            Rgb c=mix(Rgb{52,62,98},Rgb{34,42,70},clamp01((y-deckTop)/(H-deckTop)))+Rgb{3,3,4}*speckle(x,y);
            // A lit edge along the top and the outline, darker in towards the sides.
            c=mix(c,Rgb{108,120,156},clamp01(1-(y-deckTop)/2.5f)*0.7f);
            return c*(1-0.3f*clamp01(1+deck(x,y)/5));
        });
        canvas.paint(0,deckTop-2,W,deckTop+2,[&](float,float y) {return canvas.edge(std::fabs(y-deckTop+0.6f)-0.6f)*0.6f;},
                     [](float,float,Rgb) {return Rgb{24,30,48};});
    }

    // The recessed chrome tray: rounded at the top, closing at the deck's top or, hidden, under the keys.
    const float trayBottom=view.keyboard ? deckTop+20 : row-6;
    auto tray=[&](float x,float y) {
        const SDL_Rect r{22,int(join),int(W-44),int(trayBottom-join)};
        const float d=deviceRoundedDistance(r,14,x,y);
        return view.keyboard ? std::max(d,y-deckTop) : d;
    };
    canvas.paint(0,join-3,W,trayBottom+3,[&](float x,float y) {return canvas.edge(std::fabs(tray(x,y)-0.8f)-0.8f)*0.7f;},
                 [](float,float,Rgb) {return Rgb{90,94,104};});
    canvas.paint(0,join-3,W,trayBottom+3,[&](float x,float y) {return canvas.edge(tray(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-join)/50);
        Rgb c=mix(Rgb{200,206,216},Rgb{112,118,132},t);
        c=c+Rgb{50,48,44}*std::exp(-std::pow((y-join-6)/3,2.f));
        // Shadow under the tray's top lip.
        c=c*(1-0.4f*clamp01(1+tray(x,y)/3)*clamp01((join+5-y)/5));
        return c+Rgb{4,4,5}*speckle(x,y);
    });

    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || deviceNavigatorButton(profile,b))continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        paintIpaqRoundKey(canvas,r,down(b.key),b.icon,0.92f,true);
    }
    // The five-way sits in a chrome-edged dark rounded surround that hangs below the tray.
    {
        SDL_Rect s=profile.navigator;s.x+=ox-3;s.y-=3;s.w+=6;s.h+=6;
        const float sc=profile.navigatorCorner+3;
        auto ds=[&](float x,float y) {return deviceRoundedDistance(s,sc,x,y);};
        canvas.paint(s.x-4,s.y-4,s.x+s.w+4,s.y+s.h+6,[&](float x,float y) {return clamp01((2-ds(x,y-1.6f))/4)*0.4f;},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        canvas.paint(s.x-4,s.y-4,s.x+s.w+4,s.y+s.h+6,[&](float x,float y) {return canvas.edge(ds(x,y)-1.6f);},
                     [&](float,float y,Rgb) {return mix(Rgb{236,240,246},Rgb{130,136,150},clamp01((y-s.y)/s.h));});
        canvas.paint(s.x-3,s.y-3,s.x+s.w+3,s.y+s.h+5,[&](float x,float y) {return canvas.edge(ds(x,y));},
                     [&](float,float y,Rgb) {return mix(Rgb{40,44,54},Rgb{14,15,19},clamp01((y-s.y)/s.h));});
    }
    // Mirror chrome: a bright rim, a darker dish and a chrome select key.
    paintNavigator(canvas,profile,ox,pressed,{Rgb{16,18,24},Rgb{240,242,246},Rgb{118,122,132},Rgb{186,192,202},
                                              Rgb{82,88,100},Rgb{255,255,255},9,0.45f,0.35f,0.6f,
                                              Rgb{14,16,22},Rgb{236,239,244},Rgb{132,138,150},Rgb{255,255,255}});
    if(!view.keyboard)return;

    const SilverKeyLook keys{Rgb{40,44,54},Rgb{242,245,250},Rgb{168,176,192},Rgb{14,14,16},Rgb{132,140,158},
                             Rgb{22,24,30},Rgb{22,24,30},1.3f,0.66f};
    // The number keys (U I O, J K L, N M, 9 and 0) are a darker grey.
    const SilverKeyLook numberKeys{Rgb{40,44,54},Rgb{190,194,202},Rgb{124,130,144},Rgb{10,10,12},Rgb{132,140,158},
                                   Rgb{22,24,30},Rgb{22,24,30},1.3f,0.62f};
    auto numberKey=[](int index) {
        for(int n:{6,7,8,16,17,18,26,27,28,36})if(index==n)return true;
        return false;
    };
    const Rgb blue{26,104,196};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        const int index=b.key-keyIdKeyboard;
        if(b.section!=DeviceControlSection::keyboard || index<0 || index>=39)continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        const bool held=down(b.key);
        const float kc=deviceButtonCorner(profile,b);
        // A soft shadow on the panel below each dome.
        auto dk=[&](float x,float y) {return deviceRoundedDistance(r,kc,x,y);};
        canvas.paint(r.x-4,r.y-2,r.x+r.w+4,r.y+r.h+6,[&](float x,float y) {return clamp01((3-dk(x,y-2.2f))/5)*0.4f;},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        paintSilverKey(canvas,r,kc,held,b.icon,1,numberKey(index) ? numberKeys : keys,false);
        const float sink=held ? 0.7f : 0,cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f+sink;
        const Rgb ink=held ? Rgb{58,60,66} : Rgb{22,24,30};
        const Rgb fn=held ? blue*0.6f : blue;
        const auto& legend=h4350Legends[index];
        auto text=[&](const char* s,float gx,float gy,float size,float weight,Rgb colour) {
            const float hw=tg50TextWidth(s,size)*0.5f+2,ty=gy-3*size;
            canvas.paint(gx-hw,ty-2*size-1,gx+hw,ty+8*size+1,[&](float x,float y) {
                return canvas.edge(tg50TextDistance(s,x-gx,y-ty,size)-weight);
            },[&](float,float,Rgb) {return colour;});
        };
        auto mark=[&](float gx,float gy,float reach,Rgb colour,auto distance) {
            canvas.paint(gx-reach,gy-reach,gx+reach,gy+reach,[&](float x,float y) {
                return canvas.edge(distance(x-gx,y-gy));
            },[&](float,float,Rgb) {return colour;});
        };
        const bool word=std::strlen(legend.face)>1,small=*legend.blue!=0 || (legend.mark>=H4350Mark::up && legend.mark<=H4350Mark::right);
        if(word && *legend.blue) {
            // Shift, with Lock above it in blue.
            text(legend.blue,cx,cy-5.5f,0.72f,0.42f,fn);
            text(legend.face,cx,cy+4.5f,0.85f,0.5f,ink);
        } else if(word) {
            text(legend.face,cx,cy,0.95f,0.55f,ink);
        } else if(*legend.face) {
            text(legend.face,small ? cx+2.5f : cx,small ? cy+1.5f : cy,1.55f,0.8f,ink);
            // T's underscore is printed up level with the other function characters.
            if(*legend.blue)text(legend.blue,cx-7.5f,*legend.blue=='_' ? cy-10 : cy-7,0.85f,0.5f,fn);
        }
        switch(legend.mark) {
            case H4350Mark::del: case H4350Mark::enter: {
                // The blue word above, a black arrow under it: left for Del, a return for OK.
                text(legend.blue,cx,cy-5.5f,0.85f,0.5f,fn);
                const bool enter=legend.mark==H4350Mark::enter;
                mark(cx,cy+4.5f,10,ink,[&](float u,float v) {
                    float d=enter ? std::min(segment(u,v,6,-4,6,1),segment(u,v,6,1,-6,1)) : segment(u,v,-6,0,6,0);
                    const float hx=-6,hy=enter ? 1.f : 0.f;
                    d=std::min({d,segment(u,v,hx,hy,hx+3,hy-2.6f),segment(u,v,hx,hy,hx+3,hy+2.6f)});
                    return d-0.75f;
                });
                break;
            }
            case H4350Mark::up: case H4350Mark::down: case H4350Mark::left: case H4350Mark::right: {
                // A small blue triangle where the function character goes.
                const float a=legend.mark==H4350Mark::up ? -1.5708f : legend.mark==H4350Mark::down ? 1.5708f
                             : legend.mark==H4350Mark::left ? 3.14159f : 0.f;
                const float ca=std::cos(a),sa=std::sin(a);
                mark(cx-7.5f,cy-6.5f,6,fn,[&](float u,float v) {
                    const float px=u*ca+v*sa,py=-u*sa+v*ca;
                    return std::max({-px-2.2f,px*0.5f+std::fabs(py)*0.87f-1.8f})-0.2f;
                });
                break;
            }
            case H4350Mark::fn:
                mark(cx,cy,9,fn,[&](float u,float v) {return std::hypot(u,v)-5.8f;});
                break;
            case H4350Mark::start: case H4350Mark::today: {
                const auto icon=legend.mark==H4350Mark::start ? DeviceControlIcon::start : DeviceControlIcon::today;
                const float k=0.78f;
                mark(cx,cy,11,ink,[&](float u,float v) {return iconDistance(icon,u/k,v/k)*k-0.6f;});
                break;
            }
            case H4350Mark::accents: {
                // The accent key's a-acute and u-diaeresis in blue at the left of the space bar.
                const float gx=r.x+16,gy=cy+1;
                text("au",gx,gy,1.1f,0.6f,fn);
                mark(gx,gy,12,fn,[&](float u,float v) {
                    return std::min({segment(u,v,-3.8f,-3.6f,-2.2f,-5.6f),std::hypot(u-1.9f,v+4.4f)-0.8f,
                                     std::hypot(u-4.5f,v+4.4f)-0.8f})-0.4f;
                });
                break;
            }
            default: break;
        }
    }
}

// What's printed on each Treo 650 keyboard key, in treoKey order: the face, the Alt character at
// its upper right, a drawn mark and whether the key is one of the dark number keys.
enum class TreoMark { none, sun, backspace, enter, shiftFind, shift, contrast, menu };
struct TreoLegend { const char* face; const char* alt; TreoMark mark; bool dark; };
const TreoLegend treo650Legends[35]={
    {"Q","/",TreoMark::none,false},{"W","+",TreoMark::none,false},{"E","1",TreoMark::none,true},
    {"R","2",TreoMark::none,true},{"T","3",TreoMark::none,true},{"Y","(",TreoMark::none,false},
    {"U",")",TreoMark::none,false},{"I","@",TreoMark::none,false},{"O","\"",TreoMark::none,false},
    {"P","",TreoMark::sun,false},
    {"A","&",TreoMark::none,false},{"S","-",TreoMark::none,false},{"D","4",TreoMark::none,true},
    {"F","5",TreoMark::none,true},{"G","6",TreoMark::none,true},{"H","$",TreoMark::none,false},
    {"J","!",TreoMark::none,false},{"K",":",TreoMark::none,false},{"L","'",TreoMark::none,false},
    {"","",TreoMark::backspace,false},
    {"","",TreoMark::none,true},{"Z","*",TreoMark::none,false},{"X","7",TreoMark::none,true},
    {"C","8",TreoMark::none,true},{"V","9",TreoMark::none,true},{"B","#",TreoMark::none,false},
    {"N","?",TreoMark::none,false},{"M",",",TreoMark::none,false},{".","",TreoMark::none,false},
    {"","",TreoMark::enter,false},
    {"","",TreoMark::shiftFind,false},{"0","",TreoMark::none,true},{"","",TreoMark::none,false},
    {"Alt","",TreoMark::none,false},{"","",TreoMark::shift,false},
};
// The Treo 600's: the 650's rows with contrast on P, then Shift and Find, 0, the space bar and, at
// treoKey 35, menu. 33 and 34 aren't on its keyboard.
const TreoLegend treo600Legends[36]={
    {"Q","/",TreoMark::none,false},{"W","+",TreoMark::none,false},{"E","1",TreoMark::none,true},
    {"R","2",TreoMark::none,true},{"T","3",TreoMark::none,true},{"Y","(",TreoMark::none,false},
    {"U",")",TreoMark::none,false},{"I","@",TreoMark::none,false},{"O","\"",TreoMark::none,false},
    {"P","",TreoMark::contrast,false},
    {"A","&",TreoMark::none,false},{"S","-",TreoMark::none,false},{"D","4",TreoMark::none,true},
    {"F","5",TreoMark::none,true},{"G","6",TreoMark::none,true},{"H","$",TreoMark::none,false},
    {"J","!",TreoMark::none,false},{"K",":",TreoMark::none,false},{"L","'",TreoMark::none,false},
    {"","",TreoMark::backspace,false},
    {"","",TreoMark::none,true},{"Z","*",TreoMark::none,false},{"X","7",TreoMark::none,true},
    {"C","8",TreoMark::none,true},{"V","9",TreoMark::none,true},{"B","#",TreoMark::none,false},
    {"N","?",TreoMark::none,false},{"M",",",TreoMark::none,false},{".","",TreoMark::none,false},
    {"","",TreoMark::enter,false},
    {"","",TreoMark::shiftFind,false},{"0","",TreoMark::none,true},{"","",TreoMark::none,false},
    {"","",TreoMark::none,false},{"","",TreoMark::none,false},{"menu","",TreoMark::none,false},
};
// The Treo 680's, 700p's, 755p's and Centro's: the 650's rows, then Shift and Find, 0, the space
// bar, Alt and, at treoKey 35, Menu with its list mark. 34 isn't on their keyboards.
const TreoLegend treo700Legends[36]={
    {"Q","/",TreoMark::none,false},{"W","+",TreoMark::none,false},{"E","1",TreoMark::none,true},
    {"R","2",TreoMark::none,true},{"T","3",TreoMark::none,true},{"Y","(",TreoMark::none,false},
    {"U",")",TreoMark::none,false},{"I","@",TreoMark::none,false},{"O","\"",TreoMark::none,false},
    {"P","",TreoMark::sun,false},
    {"A","&",TreoMark::none,false},{"S","-",TreoMark::none,false},{"D","4",TreoMark::none,true},
    {"F","5",TreoMark::none,true},{"G","6",TreoMark::none,true},{"H","$",TreoMark::none,false},
    {"J","!",TreoMark::none,false},{"K",":",TreoMark::none,false},{"L","'",TreoMark::none,false},
    {"","",TreoMark::backspace,false},
    {"","",TreoMark::none,true},{"Z","*",TreoMark::none,false},{"X","7",TreoMark::none,true},
    {"C","8",TreoMark::none,true},{"V","9",TreoMark::none,true},{"B","#",TreoMark::none,false},
    {"N","?",TreoMark::none,false},{"M",",",TreoMark::none,false},{".","",TreoMark::none,false},
    {"","",TreoMark::enter,false},
    {"","",TreoMark::shiftFind,false},{"0","",TreoMark::none,true},{"","",TreoMark::none,false},
    {"Alt","",TreoMark::none,false},{"","",TreoMark::none,false},{"","",TreoMark::menu,false},
};

// One Treo keyboard key's legend centred at kx, ky: the face, the Alt character at its upper
// right (upper left with altLeft) and its mark, all in ink. With bigDigits a number key's digit is
// the big one, over a small letter.
void paintTreoLegend(Canvas& canvas, const TreoLegend& legend, float kx, float ky, Rgb ink, bool altLeft=false, bool bigDigits=false) {
    auto text=[&](const char* t,float gx,float gy,float size,float weight) {
        const float hw=tg50TextWidth(t,size)*0.5f+2,ty=gy-3*size;
        canvas.paint(gx-hw,ty-2*size-1,gx+hw,ty+8*size+1,[&](float x,float y) {
            return canvas.edge(tg50TextDistance(t,x-gx,y-ty,size)-weight);
        },[&](float,float,Rgb) {return ink;});
    };
    auto mark=[&](float gx,float gy,float reach,auto distance) {
        canvas.paint(gx-reach,gy-reach,gx+reach,gy+reach,[&](float x,float y) {
            return canvas.edge(distance(x-gx,y-gy));
        },[&](float,float,Rgb) {return ink;});
    };
    // An outlined up arrow, for Shift.
    auto upArrow=[&](float u,float v) {
        const std::array<std::array<float,2>,7> a{{{0,-5},{4.6f,-0.4f},{1.8f,-0.4f},{1.8f,4},{-1.8f,4},{-1.8f,-0.4f},{-4.6f,-0.4f}}};
        return std::fabs(polygon(u,v,a))-0.55f;
    };
    if(bigDigits && legend.dark && *legend.face) {
        const bool zero=!*legend.alt;
        text(zero ? "Alt" : legend.face,kx-5.5f,zero ? ky+2 : ky+5,zero ? 0.62f : 1.15f,zero ? 0.4f : 0.65f);
        text(zero ? legend.face : legend.alt,zero ? kx+5.5f : kx+4,zero ? ky : ky-2,1.7f,0.95f);
        return;
    }
    const bool word=std::strlen(legend.face)>1;
    if(word)text(legend.face,kx,ky+0.5f,1.05f,0.6f);
    else if(!std::strcmp(legend.face,"."))mark(kx,ky+4,3,[](float u,float v) {return std::hypot(u,v)-1.6f;});
    else if(*legend.face)text(legend.face,altLeft && *legend.alt ? kx+2.5f :
                              *legend.alt || legend.mark==TreoMark::sun || legend.mark==TreoMark::contrast ? kx-2.5f : kx,
                              ky+2.5f,1.6f,0.95f);
    if(*legend.alt)text(legend.alt,altLeft ? kx-7 : kx+7,ky-7.5f,0.85f,0.5f);
    switch(legend.mark) {
        case TreoMark::sun:
            mark(kx+7,ky-8,6,[&](float u,float v) {
                float d=ring(u,v,0,0,1.6f)-0.45f;
                for(int n=0;n<8;++n) {
                    const float c=std::cos(degrees(45*n)),sn=std::sin(degrees(45*n));
                    d=std::min(d,segment(u,v,2.8f*c,2.8f*sn,4.2f*c,4.2f*sn)-0.4f);
                }
                return d;
            });
            break;
        case TreoMark::contrast:
            // A ring with its left half filled.
            mark(kx+7,ky-8,6,[&](float u,float v) {
                return std::min(ring(u,v,0,0,2.6f)-0.45f,std::max(std::hypot(u,v)-2.6f,u));
            });
            break;
        case TreoMark::backspace:
            mark(kx,ky,10,[&](float u,float v) {
                return std::min({segment(u,v,-6,0,6,0),segment(u,v,-6,0,-2.6f,-3),segment(u,v,-6,0,-2.6f,3)})-0.9f;
            });
            break;
        case TreoMark::enter:
            mark(kx,ky,10,[&](float u,float v) {
                return std::min({segment(u,v,5,-5,5,2),segment(u,v,5,2,-5,2),segment(u,v,-5,2,-2,-1),segment(u,v,-5,2,-2,5)})-0.9f;
            });
            break;
        case TreoMark::shift:
            mark(kx,ky,8,upArrow);
            break;
        case TreoMark::shiftFind:
            // Shift's arrow, and Find's magnifier beside it.
            mark(kx-7,ky,8,upArrow);
            mark(kx+7,ky,8,[&](float u,float v) {
                return std::min(ring(u,v,1.2f,-1.2f,3.2f)-0.6f,segment(u,v,-1.2f,1.2f,-4.6f,4.6f)-0.9f);
            });
            break;
        case TreoMark::menu:
            // A short list with a down arrow at its lower right.
            mark(kx,ky,10,[&](float u,float v) {
                return std::min({segment(u,v,-6,-4,4,-4),segment(u,v,-6,-0.5f,1,-0.5f),segment(u,v,-6,3,1,3),
                                 segment(u,v,4.5f,-1,4.5f,4),segment(u,v,4.5f,4,2.6f,2),segment(u,v,4.5f,4,6.4f,2)})-0.7f;
            });
            break;
        default: break;
    }
}

// The 680 family's Send and End pills: a green bar across Send; on End the power mark at the
// left and a red bar.
void paintCallBars(Canvas& canvas, const SDL_Rect& r, bool end, bool held, Rgb ink) {
    const float sink=held ? 0.7f : 0,cy=r.y+r.h*0.5f+sink,cx=r.x+r.w*0.5f;
    const float shade=held ? 0.7f : 1;
    const float b0=end ? cx-r.w*0.08f : cx-r.w*0.3f,b1=cx+r.w*0.3f;
    canvas.paint(b0-2,cy-3,b1+2,cy+3,[&](float x,float y) {return canvas.edge(segment(x,y,b0,cy,b1,cy)-1.5f);},
                 [&](float x,float,Rgb) {
        const Rgb c=end ? Rgb{204,40,36} : Rgb{44,160,76};
        return c*(shade*(1.08f-0.16f*clamp01((x-b0)/(b1-b0))));
    });
    if(!end)return;
    const float px=cx-r.w*0.25f;
    canvas.paint(px-6,cy-6,px+6,cy+6,[&](float x,float y) {
        x-=px;y-=cy;
        return canvas.edge(std::min(arc(x,y,0,0.4f,3.8f,degrees(-51),degrees(231)),segment(x,y,0,-4.4f,0,0))-0.65f);
    },[&](float,float,Rgb) {return held ? ink*0.7f : ink;});
}

// Colours of one Treo 650 finish: the body (and keyboard deck) from top to bottom, the dark rails
// down its sides, the light screen surround, the chrome band, the bar keys, the five-way and the
// letter and number keys.
struct Treo650Look {
    Rgb bodyTop, bodyBottom, rail;
    float railWidth;
    Rgb surroundTop, surroundBottom, bandTop, bandBottom;
    float bandDark;
    Rgb seam;
    SilverKeyLook barKey;
    NavigatorLook navigator;
    Rgb arrow, arrowHeld;
    SilverKeyLook letter, number;
    // The keyboard's legends in treoKey order.
    const TreoLegend* legends{treo650Legends};
    int legendCount{35};
    // The band's lower edge at the sides, how far it dips under the five-way and the dip's spread.
    float bandBase{83}, bandDip{15}, bandSpread{64};
    // How dark the seam is between the lip and the band; 0 where the band runs up to the screen.
    float lipSeam{0.7f};
    // The Phone and Power icons inked like the others, and the five-way's arrows filled.
    bool plainIcons{false}, filledArrows{false};
    // The body's lower corners and how far its lower edge bows down, with the keyboard shown.
    float corner{24}, bow{9};
    // How far down the band is painted.
    float bandEnd{100};
    // The Send and End pills carry a green bar, and the power mark with a red bar; the five-way's
    // marks are short ticks in the tick colour instead of arrows (the 680, 700p and 755p).
    bool callBars{false}, tickArrows{false};
    Rgb tick{46,92,196};
    // Alt characters at the keys' upper left.
    bool altLeft{false};
    // The number keys' digits are bigger than their letters, and the light is behind the letter keys.
    bool bigDigits{false}, litLetters{false};
    // How strong the bright sweep across the band is.
    float sweep{1};
};
// The silver GSM unit: silver-grey metal, pearl letter keys and navy number keys.
const Treo650Look treo650Look{
    Rgb{146,152,160},Rgb{104,110,120},Rgb{104,110,120},0,
    Rgb{214,217,220},Rgb{184,188,193},Rgb{240,243,246},Rgb{140,146,156},0.5f,Rgb{56,60,68},
    {Rgb{70,74,84},Rgb{246,248,251},Rgb{176,182,192},Rgb{14,14,16},Rgb{250,251,253},Rgb{40,50,84},Rgb{36,42,66},1.3f,0.7f,0.12f},
    {Rgb{60,64,74},Rgb{250,251,253},Rgb{170,176,188},Rgb{208,212,220},Rgb{168,174,184},Rgb{255,255,255},7,0.4f,0.25f,0.7f,
     Rgb{34,36,44},Rgb{52,56,66},Rgb{132,138,150},Rgb{236,238,242}},
    Rgb{40,56,120},Rgb{30,40,80},
    {Rgb{58,62,70},Rgb{250,247,238},Rgb{206,202,192},Rgb{10,10,10},Rgb{176,182,192},Rgb{20,22,28},Rgb{20,22,28},1.1f,0.72f,0.22f},
    {Rgb{30,34,44},Rgb{54,72,98},Rgb{20,28,44},Rgb{26,30,40},Rgb{150,158,172},Rgb{236,240,246},Rgb{236,240,246},1.1f,0.65f,0.22f},
};
// The Sprint (CDMA) unit: near-black rails round the same silver face and chrome band, a slate
// blue keyboard deck, pale blue-silver letter keys and dark teal-blue number keys.
const Treo650Look treo650SprintLook{
    Rgb{112,130,148},Rgb{70,86,102},Rgb{22,26,30},5,
    Rgb{206,212,214},Rgb{170,178,182},Rgb{232,236,240},Rgb{118,126,136},0.55f,Rgb{14,16,20},
    {Rgb{24,28,34},Rgb{240,244,246},Rgb{168,176,184},Rgb{14,14,16},Rgb{150,158,166},Rgb{40,50,84},Rgb{36,42,66},1.3f,0.7f,0.12f},
    {Rgb{18,20,24},Rgb{246,250,250},Rgb{168,178,182},Rgb{214,222,224},Rgb{170,180,184},Rgb{255,255,255},7,0.45f,0.25f,0.7f,
     Rgb{12,14,18},Rgb{40,44,52},Rgb{124,130,142},Rgb{236,238,242}},
    Rgb{40,56,120},Rgb{30,40,80},
    {Rgb{36,44,54},Rgb{226,232,238},Rgb{168,178,188},Rgb{12,14,16},Rgb{150,168,184},Rgb{30,36,48},Rgb{30,36,48},1.1f,0.7f,0.22f},
    {Rgb{18,30,40},Rgb{56,108,134},Rgb{18,52,76},Rgb{24,30,36},Rgb{130,160,180},Rgb{232,240,244},Rgb{232,240,244},1.1f,0.65f,0.22f},
};

// The Treo 600 (Sprint): a charcoal body and keyboard deck, a silver band up to the screen holding
// round silver keys with dark icons, an oval silver five-way with small filled arrows round a
// chrome select key, dark letter keys with white legends and light grey number keys.
const Treo650Look treo600Look=[] {
    Treo650Look l=treo650Look;
    l.bodyTop=Rgb{70,72,76};l.bodyBottom=Rgb{44,46,50};l.rail=l.bodyBottom;l.railWidth=0;
    l.surroundTop=Rgb{214,214,212};l.surroundBottom=Rgb{204,204,202};
    l.bandTop=Rgb{226,226,223};l.bandBottom=Rgb{186,186,183};l.bandDark=0;l.sweep=0;l.seam=Rgb{26,27,30};
    l.barKey={Rgb{40,42,46},Rgb{246,246,244},Rgb{184,186,186},Rgb{14,14,14},Rgb{236,236,234},
              Rgb{34,36,40},Rgb{30,32,36},1.4f,0.7f,0.14f};
    l.navigator={Rgb{40,42,46},Rgb{250,250,249},Rgb{170,172,172},Rgb{222,222,220},Rgb{186,188,188},Rgb{255,255,255},
                 6,0.4f,0.2f,0.72f,Rgb{60,62,66},Rgb{220,222,224},Rgb{104,108,114},Rgb{255,255,255}};
    l.arrow=Rgb{30,32,36};l.arrowHeld=Rgb{20,21,24};
    l.letter={Rgb{18,19,22},Rgb{78,80,86},Rgb{40,42,46},Rgb{12,12,14},Rgb{108,110,116},
              Rgb{240,240,240},Rgb{200,200,200},1.1f,0.65f,0.22f};
    l.number={Rgb{18,19,22},Rgb{232,232,230},Rgb{180,182,182},Rgb{10,10,10},Rgb{108,110,116},
              Rgb{24,26,30},Rgb{24,26,30},1.1f,0.72f,0.22f};
    l.legends=treo600Legends;l.legendCount=36;l.bigDigits=true;l.litLetters=true;
    l.bandBase=69;l.bandDip=20;l.bandSpread=70;l.lipSeam=0;
    l.plainIcons=true;l.filledArrows=true;
    l.corner=28;l.bow=8;
    return l;
}();

// The Treo 680, 700p and 755p: a silver face from the screen down to a lower edge dipping under
// the five-way, holding light keys with blue icons, the Send and End pills and a rounded square
// chrome five-way with blue ticks; under it the body coloured keyboard deck with pearl letter keys
// and dark grey number keys.
const Treo650Look treo700pLook=[] {
    Treo650Look l=treo600Look;
    l.bodyTop=Rgb{58,64,82};l.bodyBottom=Rgb{30,34,46};l.rail=l.bodyBottom;l.railWidth=0;
    l.surroundTop=Rgb{226,227,228};l.surroundBottom=Rgb{214,215,216};
    l.bandTop=Rgb{236,237,238};l.bandBottom=Rgb{168,170,174};l.bandDark=0.12f;l.seam=Rgb{22,24,30};
    l.barKey={Rgb{54,58,66},Rgb{248,248,249},Rgb{188,190,194},Rgb{12,12,12},Rgb{236,238,240},
              Rgb{44,84,168},Rgb{34,60,120},1.4f,0.7f,0.14f};
    l.navigator={Rgb{40,42,48},Rgb{252,252,253},Rgb{156,159,164},Rgb{214,216,220},Rgb{176,179,184},Rgb{255,255,255},
                 7,0.4f,0.2f,0.72f,Rgb{56,58,64},Rgb{240,242,245},Rgb{112,116,122},Rgb{255,255,255}};
    l.letter=treo650Look.letter;
    l.number={Rgb{18,19,22},Rgb{86,88,94},Rgb{42,44,50},Rgb{12,12,14},Rgb{108,110,116},
              Rgb{244,244,244},Rgb{200,200,200},1.1f,0.65f,0.22f};
    l.legends=treo700Legends;l.legendCount=36;l.bigDigits=false;l.litLetters=false;l.sweep=1;
    l.bandBase=95;l.bandDip=9;l.bandSpread=70;l.lipSeam=0;l.bandEnd=110;
    l.plainIcons=true;l.filledArrows=false;l.tickArrows=true;l.callBars=true;l.altLeft=true;
    l.corner=26;l.bow=8;
    return l;
}();
// The 680 (graphite): the same face on a blue-grey body.
const Treo650Look treo680Look=[] {
    Treo650Look l=treo700pLook;
    l.bodyTop=Rgb{96,104,118};l.bodyBottom=Rgb{60,66,78};l.rail=l.bodyBottom;
    return l;
}();
// The 755p (burgundy).
const Treo650Look treo755pLook=[] {
    Treo650Look l=treo700pLook;
    l.bodyTop=Rgb{106,36,50};l.bodyBottom=Rgb{66,20,30};l.rail=l.bodyBottom;
    return l;
}();

// Treo 650: the body, a thin light lip under the screen, then a chrome band whose lower edge dips
// under the egg-shaped five-way, holding silver keys with navy icons (the Phone handset green, End
// red). Below it the keyboard deck: light letter keys with dark legends and dark number keys with
// light ones, each Alt character small at its upper right, and a short chin with a curved lower
// edge. Hidden, the strip ends just under the band with small rounded corners.
void paintTreo650Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                          const DeviceControlView& view, const Treo650Look& look, bool keyboardLit) {
    const float H=view.keyboard ? profile.height : profile.height-profile.keyboardHeight;
    const float W=width,cx=W*0.5f;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // Body: rounded lower corners, and with the keyboard a lower edge that bows down in the middle.
    const float corner=view.keyboard ? look.corner : 10,bow=view.keyboard ? look.bow : 0;
    auto body=[&](float x,float y) {
        const SDL_Rect r{0,-int(corner)-2,int(W),int(H+corner)+2};
        const float u=(x-cx)/cx;
        return std::max(deviceRoundedDistance(r,corner,x,y),y-(H-bow*u*u));
    };
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{18,19,22};});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(look.bodyTop,look.bodyBottom,clamp01(y/profile.height));
        c=c+Rgb{2.5f,2.5f,2.5f}*std::sin(y*7.9f+std::sin(x*0.27f)*0.8f);
        const float t=std::fabs(x-cx)/cx;
        // Dark rails down the sides and round the lower corners, with a faint lit edge.
        if(look.railWidth>0) {
            const float rail=clamp01((body(x,y)+look.railWidth)*canvas.s/1.5f+0.5f);
            c=mix(c,look.rail+Rgb{30,32,36}*canvas.edge(std::fabs(body(x,y)+look.railWidth*0.45f)-0.4f),rail);
        }
        // The chin rolls under along the lower edge.
        return c*(1-0.14f*t*t)*(1-0.3f*clamp01(1+body(x,y)/5));
    });
    // A faint lit line where the chin turns under.
    canvas.paint(0,H-16,W,H,[&](float x,float y) {return canvas.edge(std::fabs(body(x,y)+3.2f)-0.4f)*0.35f;},
                 [](float,float,Rgb) {return Rgb{226,230,236};});
    // Inside the rails, if the finish has them.
    auto inner=[&](float x,float y) {return canvas.edge(body(x,y)+look.railWidth);};
    // The thin light lip under the screen, with the screen's dark edge along its top.
    auto lipBottom=[&](float x) {const float u=(x-cx)/cx;return 7-2.5f*u*u;};
    canvas.paint(0,0,W,9,[&](float x,float y) {return canvas.edge(y-lipBottom(x))*inner(x,y);},[&](float x,float y,Rgb) {
        return mix(look.surroundTop,look.surroundBottom,clamp01(y/7))+Rgb{3,3,3}*speckle(x,y);
    });
    canvas.paint(0,0,W,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{40,42,46};});
    // Chrome band: bright along its top, a dark reflection across the middle, lit again below.
    // Hidden, its dip stops short of the strip's end.
    auto bandBottom=[&](float x) {
        const float b=look.bandBase+look.bandDip*std::exp(-std::pow((x-cx)/look.bandSpread,2.f));
        return view.keyboard ? b : std::min(b,H-2.5f);
    };
    auto band=[&](float x,float y) {return std::max(lipBottom(x)-y,y-bandBottom(x));};
    const float bandEnd=std::min(H,look.bandEnd);
    canvas.paint(0,4,W,bandEnd,[&](float x,float y) {return canvas.edge(band(x,y))*inner(x,y);},[&](float x,float y,Rgb) {
        const float t=clamp01((y-lipBottom(x))/(bandBottom(x)-lipBottom(x)));
        Rgb c=mix(look.bandTop,look.bandBottom,t);
        c=c*(1-look.bandDark*std::exp(-std::pow((t-0.52f)/0.13f,2.f)));
        c=c+Rgb{24,24,26}*std::exp(-std::pow((t-0.86f)/0.07f,2.f));
        // A bright sweep from the five-way out under the pills, as the raised chrome catches the light.
        const float sweep=y-(30+0.0016f*(x-cx)*(x-cx));
        c=c+Rgb{30,30,32}*std::exp(-sweep*sweep/6)*clamp01((std::fabs(x-cx)-50)/20)*look.sweep;
        return c+Rgb{3,3,3}*std::sin(x*0.9f+y*0.2f);
    });
    // Dark seams above and below the band.
    canvas.paint(0,4,W,bandEnd,[&](float x,float y) {
        return std::max(canvas.edge(std::fabs(y-lipBottom(x))-0.5f)*look.lipSeam,canvas.edge(std::fabs(y-bandBottom(x))-0.6f)*0.8f);
    },[&](float,float,Rgb) {return look.seam;});

    const SilverKeyLook& silver=look.barKey;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || deviceNavigatorButton(profile,b))continue;
        const SDL_Rect r=shifted(b.bounds);
        const bool held=down(b.key);
        auto dk=[&](float x,float y) {return deviceRoundedDistance(r,deviceButtonCorner(profile,b),x,y);};
        canvas.paint(r.x-4,r.y-2,r.x+r.w+4,r.y+r.h+6,[&](float x,float y) {return clamp01((3-dk(x,y-2.2f))/5)*0.35f;},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        paintSilverKey(canvas,r,deviceButtonCorner(profile,b),held,b.icon,1,silver,false);
        if(look.callBars && (b.key==keyIdHard4 || b.key==keyIdPower)) {
            paintCallBars(canvas,r,b.key==keyIdPower,held,silver.ink);
            continue;
        }
        const Rgb ink=look.plainIcons ? silver.ink : b.key==keyIdHard1 ? Rgb{36,150,64} :
                      b.key==keyIdPower ? Rgb{206,36,36} : silver.ink;
        const float k=r.h<24 ? 0.8f : 1.05f,kcx=r.x+r.w*0.5f,kcy=r.y+r.h*0.5f+(held ? 0.7f : 0);
        canvas.paint(kcx-11*k,kcy-11*k,kcx+11*k,kcy+11*k,[&](float x,float y) {
            const float w=b.icon==DeviceControlIcon::phone || b.icon==DeviceControlIcon::phoneEnd ? 0.9f : 0.6f;
            return canvas.edge(iconDistance(b.icon,(x-kcx)/k,(y-kcy)/k)*k-w*k);
        },[&](float,float,Rgb) {return held ? ink*0.7f : ink;});
    }
    // Five-way: a silver egg with printed navy outline arrows round a dark chrome select key.
    paintNavigator(canvas,profile,ox,pressed,look.navigator);
    {
        SDL_Rect n=profile.navigator;n.x+=ox;
        const float ncx=n.x+n.w*0.5f,ncy=n.y+n.h*0.5f;
        const struct {float x,y,a;} arrows[]={{ncx,n.y+7.f,-1.5708f},{ncx,n.y+n.h-7.f,1.5708f},
                                               {n.x+8.f,ncy,3.14159f},{n.x+n.w-8.f,ncy,0}};
        const KeyId keys[]={keyIdUp,keyIdDown,keyIdLeft,keyIdRight};
        for(int i=0;i<4;++i) {
            const auto& a=arrows[i];
            const float ca=std::cos(a.a),sa=std::sin(a.a);
            if(look.tickArrows) {
                // A short tick pointing at the centre, a little in from the rim.
                const float tx=a.x-ca*1.5f,ty=a.y-sa*1.5f;
                const Rgb ink=down(keys[i]) ? look.tick*0.6f : look.tick;
                canvas.paint(tx-6,ty-6,tx+6,ty+6,[&](float x,float y) {
                    return canvas.edge(segment(x,y,tx-ca*2.8f,ty-sa*2.8f,tx+ca*2.8f,ty+sa*2.8f)-0.6f);
                },[&](float,float,Rgb) {return ink;});
                continue;
            }
            const Rgb ink=down(keys[i]) ? look.arrowHeld : look.arrow;
            canvas.paint(a.x-6,a.y-6,a.x+6,a.y+6,[&](float x,float y) {
                const float px=(x-a.x)*ca+(y-a.y)*sa,py=-(x-a.x)*sa+(y-a.y)*ca;
                const float d=std::max(-px-2.2f,px*0.5f+std::fabs(py)*0.87f-1.8f);
                return canvas.edge(look.filledArrows ? d : std::fabs(d+0.35f)-0.45f);
            },[&](float,float,Rgb) {return ink;});
        }
    }
    if(!view.keyboard)return;

    const SilverKeyLook& pearl=look.letter;
    const SilverKeyLook& navy=look.number;
    const TreoLegend* legends=look.legends;
    const int legendCount=look.legendCount;
    const bool altLeft=look.altLeft;
    const auto& finish=look;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section==DeviceControlSection::keyboard && b.key==keyIdHome) {
            // The Treo 600's Home key: a small round letter key with the house printed on it.
            const SDL_Rect r=shifted(b.bounds);
            const bool held=down(b.key);
            const float kc=deviceButtonCorner(profile,b);
            auto dk=[&](float x,float y) {return deviceRoundedDistance(r,kc,x,y);};
            canvas.paint(r.x-4,r.y-2,r.x+r.w+4,r.y+r.h+6,[&](float x,float y) {return clamp01((3-dk(x,y-2.2f))/5)*0.45f;},
                         [](float,float,Rgb) {return Rgb{0,0,0};});
            SilverKeyLook home=pearl;
            if(keyboardLit)home.ink=home.inkHeld=Rgb{210,229,249};
            paintSilverKey(canvas,r,kc,held,b.icon,0.75f,home);
            continue;
        }
        const int index=b.key-keyIdKeyboard;
        if(b.section!=DeviceControlSection::keyboard || index<0 || index>=legendCount)continue;
        const auto& legend=legends[index];
        const auto& look=legend.dark ? navy : pearl;
        const SDL_Rect r=shifted(b.bounds);
        const bool held=down(b.key);
        const float kc=deviceButtonCorner(profile,b);
        auto dk=[&](float x,float y) {return deviceRoundedDistance(r,kc,x,y);};
        canvas.paint(r.x-4,r.y-2,r.x+r.w+4,r.y+r.h+6,[&](float x,float y) {return clamp01((3-dk(x,y-2.2f))/5)*0.45f;},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        paintSilverKey(canvas,r,kc,held,b.icon,1,look,false);
        const float sink=held ? 0.7f : 0,kx=r.x+r.w*0.5f,ky=r.y+r.h*0.5f+sink;
        const Rgb ink = keyboardLit && legend.dark != finish.litLetters ? Rgb{210, 229, 249} :
                        held ? look.ink*0.8f+look.faceBottom*0.2f : look.ink;
        paintTreoLegend(canvas,legend,kx,ky,ink,altLeft,finish.bigDigits);
    }
}

// Palm Tungsten T5: a graphite body lit from above, the LCD's dark lower edge along the top. Each
// pair of light grey app keys sits in dark pockets in a shallow tray running in under the wide
// rounded chrome five-way, whose big select key is light silver. The lower edge rolls under into
// rounded corners.
void paintTungstenT5Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const Rgb graphite{82,84,90};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(graphite*1.08f,graphite*0.84f,std::pow(y/H,1.2f))+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.12f*t*t);
    });
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{20,21,24};});
    canvas.paint(0,1,W,6,[&](float,float y) {return 0.18f*clamp01(1-std::fabs(y-2.6f)/2);},
                 [](float,float,Rgb) {return Rgb{12,12,14};});
    // A shallow tray under each pair of app keys, running in under the five-way.
    const SDL_Rect nav=shifted(profile.navigator);
    const auto& k0=profile.buttons[0].bounds;const auto& k3=profile.buttons[3].bounds;
    const int t0=k0.y-9,t1=k0.y+k0.h+9;
    for(const auto& tray:{SDL_Rect{ox+k0.x-8,t0,nav.x+14-(ox+k0.x-8),t1-t0},
                          SDL_Rect{nav.x+nav.w-14,t0,ox+k3.x+k3.w+8-(nav.x+nav.w-14),t1-t0}}) {
        auto d=[&](float x,float y) {return deviceRoundedDistance(tray,12,x,y);};
        canvas.paint(tray.x-2,tray.y-2,tray.x+tray.w+2,tray.y+tray.h+3,[&](float x,float y) {return canvas.edge(d(x,y));},
                     [&](float,float y,Rgb c) {return c*(0.74f+0.1f*clamp01((y-tray.y)/tray.h));});
        canvas.paint(tray.x-2,tray.y-2,tray.x+tray.w+2,tray.y+tray.h+3,[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)-0.6f)-0.45f)*clamp01(0.1f+(y-tray.y)/tray.h)*0.45f;
        },[](float,float,Rgb) {return Rgb{150,154,162};});
    }
    paintSmoothFoot(canvas,W,H-40,H,6,30,8,Rgb{150,154,162},0.45f);

    const SilverKeyLook keys{Rgb{18,19,22},Rgb{196,198,203},Rgb{146,149,156},Rgb{10,10,11},Rgb{112,116,124},
                             Rgb{46,48,54},Rgb{40,42,48},1.8f,0.72f,0.14f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(deviceNavigatorButton(profile,button))continue;
        SDL_Rect key=shifted(button.bounds);
        key.x+=2;key.y+=2;key.w-=4;key.h-=4;
        paintSilverKey(canvas,key,deviceButtonCorner(profile,button)-2,down(button.key),button.icon,0.95f,keys);
    }
    paintNavigator(canvas,profile,ox,pressed,{Rgb{16,17,20},Rgb{250,251,253},Rgb{146,150,158},Rgb{196,199,205},
                                              Rgb{148,152,159},Rgb{255,255,255},8,0.5f,0.2f,0.7f,
                                              Rgb{36,38,44},Rgb{234,236,240},Rgb{168,172,180},Rgb{255,255,255}});
}

// Palm LifeDrive: the satin silver frame, its lower corners rolling under, holding a darker key
// plate in a recess. A seam splits the plate across its middle into the four flat keys, each with
// its mark printed in grey at its outer end, round a big oval chrome five-way ring with a convex
// silver select key. A held key darkens its part of the plate.
void paintLifeDriveControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const Rgb silver{186,187,189},plate{160,158,154};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(silver*1.05f,silver*0.9f,std::pow(y/H,1.1f))+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.08f*t*t);
    });
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{30,31,34};});
    paintSmoothFoot(canvas,W,H-56,H,3,44,8,Rgb{244,245,247},0.5f);
    const SDL_Rect pr=shifted(lifeDrivePlate);
    SDL_Rect nav=shifted(profile.navigator);
    auto dp=[&](float x,float y) {return deviceRoundedDistance(pr,5,x,y);};
    auto dn=[&](float x,float y) {return deviceNavigatorDistance(profile,nav,x,y);};
    const float x0=pr.x-5,y0=pr.y-5,x1=pr.x+pr.w+5,y1=pr.y+pr.h+5;
    // The recess: a lit chamfer on the frame round it, strongest below, and a dark line at its edge.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(dp(x,y)-1.8f)-0.9f)*(0.3f+0.5f*clamp01((y-pr.y)/pr.h));
    },[](float,float,Rgb) {return Rgb{246,247,249};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(dp(x,y)-0.2f)-0.5f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{92,92,94};});
    const float seam=profile.select.y+profile.select.h*0.5f;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(dp(x,y)+0.3f);},[&](float x,float y,Rgb) {
        // Each half lit along its top.
        const float t=y<seam ? (y-pr.y)/(seam-pr.y) : (y-seam)/(pr.y+pr.h-seam);
        Rgb c=mix(plate*1.07f,plate*0.93f,clamp01(t))+Rgb{1.2f,1.2f,1.2f}*speckle(x,y);
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            if(deviceNavigatorButton(profile,b) || !down(b.key))continue;
            const SDL_Rect r=shifted(b.bounds);
            if(x>=r.x && x<r.x+r.w && y>=r.y && y<r.y+r.h)c=c*0.8f;
        }
        return c;
    });
    // The seam: a dark line with a lit line under it, stopping at the ring.
    canvas.paint(pr.x,seam-2,pr.x+pr.w,seam+3,[&](float x,float y) {
        return canvas.edge(std::fabs(y-seam+0.3f)-0.55f)*0.85f*clamp01(dn(x,y)-1)*canvas.edge(dp(x,y)+1);
    },[](float,float,Rgb) {return Rgb{82,82,84};});
    canvas.paint(pr.x,seam-1,pr.x+pr.w,seam+4,[&](float x,float y) {
        return canvas.edge(std::fabs(y-seam-1.2f)-0.5f)*0.6f*clamp01(dn(x,y)-1)*canvas.edge(dp(x,y)+1);
    },[](float,float,Rgb) {return Rgb{214,213,210};});
    // Marks in grey at each key's middle.
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        const SDL_Rect r=shifted(b.bounds);
        const float kcx=r.x+r.w*0.5f,kcy=r.y+r.h*0.5f,k=1.05f;
        const Rgb ink=down(b.key) ? Rgb{96,95,92} : Rgb{118,117,114};
        canvas.paint(kcx-11*k,kcy-11*k,kcx+11*k,kcy+11*k,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-kcx)/k,(y-kcy)/k)*k-0.55f*k);
        },[&](float,float,Rgb) {return ink;});
    }
    paintNavigator(canvas,profile,ox,pressed,{Rgb{58,58,60},Rgb{222,220,216},Rgb{104,103,100},Rgb{74,74,74},
                                              Rgb{92,92,92},Rgb{250,250,250},12,0.45f,0,0.7f,
                                              Rgb{52,52,54},Rgb{176,174,170},Rgb{104,103,100},Rgb{226,226,224}});
}

// Palm Centro (black): a glossy body with big rounded lower corners. Under the screen a strip of
// the face, then the silver band edge to edge: the tall raised Send key with its green bar at the
// left end, End with the power mark between red bars at the right, the flat Phone, Calendar, Home
// and Mail parts with grey-blue marks, split by seams, and an oval chrome ring round the big
// silver select key. Below it the keyboard deck: glossy black keys with white legends, white
// number keys with dark ones. Hidden, the strip ends just under the band.
void paintCentroControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                         const DeviceControlView& view, bool keyboardLit) {
    const float H=view.keyboard ? profile.height : profile.height-profile.keyboardHeight;
    const float W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const float corner=view.keyboard ? 64 : 10;
    auto body=[&](float x,float y) {
        const SDL_Rect r{0,-int(corner)-2,int(W),int(H+corner)+2};
        return deviceRoundedDistance(r,corner,x,y);
    };
    const Rgb black{36,37,42};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(black*1.2f,black*0.8f,clamp01(y/profile.height))+Rgb{1.2f,1.2f,1.2f}*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.1f*t*t)*(1-0.4f*clamp01(1+body(x,y)/6));
    });
    canvas.paint(0,H*0.4f,W,H,[&](float x,float y) {return canvas.edge(std::fabs(body(x,y)+2.6f)-0.45f)*0.4f;},
                 [](float,float,Rgb) {return Rgb{150,152,160};});
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{10,10,12};});
    // The silver band, edge to edge inside a thin rim of the body.
    const SDL_Rect band{4,centroBandTop,int(W)-8,centroBandBottom-centroBandTop};
    auto db=[&](float x,float y) {return deviceRoundedDistance(band,3,x,y);};
    SDL_Rect nav=shifted(profile.navigator);
    auto dn=[&](float x,float y) {return deviceNavigatorDistance(profile,nav,x,y);};
    const float seam=band.y+band.h*0.5f;
    canvas.paint(0,band.y-2,W,band.y+band.h+4,[&](float x,float y) {return clamp01((2-db(x,y-1.5f))/4)*0.5f;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(0,band.y-1,W,band.y+band.h+1,[&](float x,float y) {return canvas.edge(db(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(Rgb{214,215,217},Rgb{178,180,183},clamp01((y-band.y)/band.h))+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            if(deviceNavigatorButton(profile,b) || !down(b.key) || b.key==keyIdHard4 || b.key==keyIdPower)continue;
            if(b.section!=DeviceControlSection::main)continue;
            const SDL_Rect r=shifted(b.bounds);
            if(x>=r.x && x<r.x+r.w && y>=r.y && y<r.y+r.h)c=c*0.8f;
        }
        return c;
    });
    canvas.paint(0,band.y-1,W,band.y+3,[&](float x,float y) {return canvas.edge(std::fabs(db(x,y)+0.8f)-0.4f)*0.7f*float(y<seam);},
                 [](float,float,Rgb) {return Rgb{250,250,252};});
    // Seams from Send to the ring and from the ring to End.
    const auto& send=profile.buttons[0].bounds;
    const float s0=ox+send.x+send.w,s1=ox+profile.width-send.x-send.w;
    canvas.paint(s0,seam-2,s1,seam+3,[&](float x,float y) {
        return canvas.edge(std::fabs(y-seam+0.3f)-0.55f)*0.9f*clamp01(dn(x,y)-1);
    },[](float,float,Rgb) {return Rgb{40,41,46};});
    canvas.paint(s0,seam-1,s1,seam+4,[&](float x,float y) {
        return canvas.edge(std::fabs(y-seam-1.2f)-0.5f)*0.6f*clamp01(dn(x,y)-1);
    },[](float,float,Rgb) {return Rgb{238,239,241};});
    const SilverKeyLook raised{Rgb{132,134,138},Rgb{246,246,246},Rgb{206,207,210},Rgb{10,10,10},Rgb{236,237,239},
                               Rgb{90,100,116},Rgb{70,78,92},1.2f,0.75f,0.1f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || deviceNavigatorButton(profile,b))continue;
        const SDL_Rect r=shifted(b.bounds);
        const bool held=down(b.key);
        const float kcx=r.x+r.w*0.5f,kcy=r.y+r.h*0.5f;
        if(b.key==keyIdHard4 || b.key==keyIdPower) {
            paintSilverKey(canvas,r,deviceButtonCorner(profile,b),held,b.icon,1,raised,false);
            const float sink=held ? 0.7f : 0,cy=kcy+sink,shade=held ? 0.7f : 1;
            auto bar=[&](float ya,float yb,Rgb c) {
                canvas.paint(kcx-4,ya-3,kcx+4,yb+3,[&](float x,float y) {return canvas.edge(segment(x,y,kcx,ya,kcx,yb)-1.4f);},
                             [&](float,float,Rgb) {return c*shade;});
            };
            if(b.key==keyIdHard4)bar(cy-13,cy+13,Rgb{106,176,64});
            else {
                bar(cy-20,cy-10,Rgb{200,42,34});
                bar(cy+10,cy+20,Rgb{200,42,34});
                canvas.paint(kcx-6,cy-6,kcx+6,cy+6,[&](float x,float y) {
                    x-=kcx;y-=cy;
                    return canvas.edge(std::min(arc(x,y,0,0.4f,3.8f,degrees(-51),degrees(231)),segment(x,y,0,-4.4f,0,0))-0.6f);
                },[&](float,float,Rgb) {return Rgb{200,42,34}*shade;});
            }
            continue;
        }
        // Flat parts of the band: the mark centred towards the outer end.
        const float mx=kcx+(kcx<W*0.5f ? -4 : 4),k=0.85f;
        const Rgb ink=held ? Rgb{78,86,100} : Rgb{104,114,130};
        canvas.paint(mx-11*k,kcy-11*k,mx+11*k,kcy+11*k,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-mx)/k,(y-kcy)/k)*k-0.6f*k);
        },[&](float,float,Rgb) {return ink;});
    }
    paintNavigator(canvas,profile,ox,pressed,{Rgb{14,14,16},Rgb{252,252,253},Rgb{110,114,120},Rgb{150,152,156},
                                              Rgb{112,114,118},Rgb{255,255,255},7,0.5f,0,0.7f,
                                              Rgb{24,24,26},Rgb{242,242,243},Rgb{190,192,196},Rgb{255,255,255}});
    if(!view.keyboard)return;
    const SilverKeyLook letter{Rgb{6,6,8},Rgb{74,76,82},Rgb{22,23,26},Rgb{18,18,20},Rgb{64,66,72},
                               Rgb{240,240,242},Rgb{190,190,192},1.0f,0.6f,0.25f};
    const SilverKeyLook number{Rgb{6,6,8},Rgb{252,252,252},Rgb{202,203,206},Rgb{6,6,6},Rgb{64,66,72},
                               Rgb{24,26,32},Rgb{24,26,32},1.0f,0.72f,0.22f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        const int index=b.key-keyIdKeyboard;
        if(b.section!=DeviceControlSection::keyboard || index<0 || index>=36)continue;
        const auto& legend=treo700Legends[index];
        const auto& look=legend.dark ? number : letter;
        const SDL_Rect r=shifted(b.bounds);
        const bool held=down(b.key);
        const float kc=deviceButtonCorner(profile,b);
        auto dk=[&](float x,float y) {return deviceRoundedDistance(r,kc,x,y);};
        canvas.paint(r.x-4,r.y-2,r.x+r.w+4,r.y+r.h+6,[&](float x,float y) {return clamp01((3-dk(x,y-2.2f))/5)*0.5f;},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        paintSilverKey(canvas,r,kc,held,b.icon,1,look,false);
        const float sink=held ? 0.7f : 0,kx=r.x+r.w*0.5f,ky=r.y+r.h*0.5f+sink;
        const Rgb ink=keyboardLit && !legend.dark ? Rgb{214,230,250} : held ? look.inkHeld : look.ink;
        paintTreoLegend(canvas,legend,kx,ky,ink,true);
    }
}

// The CLIE TJ's Jog Dial: an upright chrome barrel lit along its upper middle, ridged across, in a
// dark slot. Each third darkens while its key (jog up, press, down) is held.
void paintClieTjBarrel(Canvas& canvas, const DeviceControlProfile& profile, SDL_Rect barrel, DeviceKeyMask pressed) {
    const SDL_Rect slot{barrel.x-1,barrel.y-1,barrel.w+2,barrel.h+2};
    canvas.paint(slot.x-1,slot.y-1,slot.x+slot.w+1,slot.y+slot.h+1,
                 [&](float x,float y) {return canvas.edge(deviceRoundedDistance(slot,2,x,y));},
                 [](float,float,Rgb) {return Rgb{24,24,27};});
    const float cy=barrel.y+barrel.h*0.5f,half=barrel.h*0.5f;
    canvas.paint(barrel.x,barrel.y,barrel.x+barrel.w,barrel.y+barrel.h,
                 [&](float x,float y) {return canvas.edge(deviceRoundedDistance(barrel,1.5f,x,y));},[&](float x,float y,Rgb) {
        const float v=(y-cy)/half;
        // Round in section: bright a little over the middle, dark at the top and bottom where it turns away.
        const float lit=std::pow(clamp01(1-std::fabs(v+0.2f)),0.8f);
        Rgb c=mix(Rgb{58,60,66},Rgb{236,238,242},lit);
        // Fine ridges across, closer together towards the edges as they turn away.
        const float a=std::asin(std::max(-0.98f,std::min(0.98f,v)))*half;
        c=c*(0.9f+0.1f*std::cos(a*2.1f));
        // Darker at the barrel's ends, where the slot shades it.
        const float e=std::min(x-barrel.x,barrel.x+barrel.w-x);
        c=c*(0.78f+0.22f*clamp01(e/5));
        for(size_t i=0;i<profile.count;++i) {
            const auto& b=profile.buttons[i];
            if((b.key!=keyIdJogUp && b.key!=keyIdJogPress && b.key!=keyIdJogDown) || !(pressed&deviceKeyBit(b.key)))continue;
            if(y>=b.bounds.y && y<b.bounds.y+b.bounds.h)c=c*0.78f;
        }
        return c;
    });
}

// An outlined arrow pointing left (dir -1) or right (dir 1), centred at cx,cy.
void paintClieTjArrow(Canvas& canvas, float cx, float cy, float dir, float size, Rgb ink) {
    const std::array<std::array<float,2>,3> tri{{{cx+dir*size*0.75f,cy},{cx-dir*size*0.55f,cy-size},{cx-dir*size*0.55f,cy+size}}};
    canvas.paint(cx-size-2,cy-size-2,cx+size+2,cy+size+2,
                 [&](float x,float y) {return canvas.edge(std::fabs(polygon(x,y,tri))-0.55f);},[&](float,float,Rgb) {return ink;});
}

// Sony CLIE TJ25 and TJ35 (satin silver), TJ27 (pewter) and TJ37 (platinum): the body lit from above
// with the silkscreen glass's lower edge along the top and rounded lower corners rolling under.
// TJ25: round satin keys with printed icons in figure-eight grooves, a pill well with the arrow
// pill and the jog barrel. TJ37: chrome bars in grooves with their icons printed above, a dark oval
// ring with glossy black square arrow keys and the barrel in its slot.
void paintClieTjControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const bool tj25=profile.style==DeviceControlStyle::tj25;
    const Rgb body=tj25 ? Rgb{168,170,174} : profile.style==DeviceControlStyle::tj27 ? Rgb{136,137,140} : Rgb{178,178,176};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.06f,body*0.9f,std::pow(y/H,1.2f))+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.08f*t*t);
    });
    // The silkscreen glass's dark lower edge and the lit step under it.
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{36,37,40};});
    canvas.paint(0,1,W,6,[&](float,float y) {return 0.55f*clamp01(1-std::fabs(y-2.8f)/1.4f);},
                 [&](float,float,Rgb) {return Rgb{240,241,244};});
    // The sides roll under all the way down.
    paintSmoothFoot(canvas,W,0,H,1,tj25 ? 16 : 30,5,Rgb{238,239,242},0.45f);

    if(tj25) {
        // Each pair of round keys in one figure-eight groove.
        for(int pair=0;pair<2;++pair) {
            const SDL_Rect a=shifted(profile.buttons[pair*2].bounds),b=shifted(profile.buttons[pair*2+1].bounds);
            const float r=a.w*0.5f+3,ax=a.x+a.w*0.5f,ay=a.y+a.h*0.5f,bx=b.x+b.w*0.5f;
            auto d=[&](float x,float y) {
                const float da=std::hypot(x-ax,y-ay)-r,db=std::hypot(x-bx,y-ay)-r,k=7;
                const float h=clamp01(0.5f+0.5f*(db-da)/k);
                return db+(da-db)*h-k*h*(1-h);
            };
            const float x0=std::min(ax,bx)-r-4,x1=std::max(ax,bx)+r+4,y0=ay-r-4,y1=ay+r+5;
            canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},
                         [&](float,float y,Rgb c) {return c*(0.9f+0.06f*clamp01((y-y0)/(y1-y0)));});
            canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
                return canvas.edge(std::fabs(d(x,y)-1.3f)-0.6f)*clamp01(0.1f+(y-ay+r*0.3f)/r)*0.8f;
            },[](float,float,Rgb) {return Rgb{242,243,246};});
            canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(d(x,y))-0.55f)*0.85f;},
                         [](float,float,Rgb) {return Rgb{88,90,95};});
        }
        const SilverKeyLook keys{Rgb{78,80,85},body*1.1f,body*0.96f,Rgb{6,6,6},Rgb{236,237,240},
                                 Rgb{112,115,122},Rgb{92,94,100},1.1f,0.86f,0.12f};
        for(int i=0;i<4;++i) {
            const auto& b=profile.buttons[i];
            paintSilverKey(canvas,shifted(b.bounds),b.corner,down(b.key),b.icon,0.82f,keys);
        }
        // The well round the arrow pill and the barrel.
        const SDL_Rect well=shifted(clieTj25Well);
        const float wc=well.h*0.5f;
        auto dw=[&](float x,float y) {return deviceRoundedDistance(well,wc,x,y);};
        canvas.paint(well.x-4,well.y-4,well.x+well.w+4,well.y+well.h+5,[&](float x,float y) {
            return canvas.edge(std::fabs(dw(x,y)-1.4f)-0.7f)*clamp01(0.15f+(y-well.y)/well.h)*0.85f;
        },[](float,float,Rgb) {return Rgb{244,245,248};});
        canvas.paint(well.x-1,well.y-1,well.x+well.w+1,well.y+well.h+1,[&](float x,float y) {return canvas.edge(dw(x,y));},
                     [&](float,float y,Rgb) {return mix(body*0.62f,body*0.8f,clamp01((y-well.y)/well.h));});
        canvas.paint(well.x-1,well.y-1,well.x+well.w+1,well.y+well.h+1,
                     [&](float x,float y) {return canvas.edge(std::fabs(dw(x,y)+0.3f)-0.5f)*0.8f;},
                     [](float,float,Rgb) {return Rgb{72,74,78};});
        // The arrow pill: satin grey, lit along its top; a held end sinks and darkens.
        const auto& lb=profile.buttons[4];
        const SDL_Rect pill=shifted(lb.shape);
        const float pc=lb.corner;
        const float leftEnd=ox+lb.bounds.x+lb.bounds.w,rightEnd=ox+profile.buttons[5].bounds.x;
        const bool leftHeld=down(keyIdLeft),rightHeld=down(keyIdRight);
        auto heldAt=[&](float x) {return (x<leftEnd && leftHeld) || (x>=rightEnd && rightHeld);};
        auto dp=[&](float x,float y) {return deviceRoundedDistance(pill,pc,x,y-(heldAt(x) ? 0.6f : 0.f));};
        canvas.paint(pill.x-1,pill.y-1,pill.x+pill.w+1,pill.y+pill.h+2,[&](float x,float y) {return canvas.edge(dp(x,y));},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-pill.y)/pill.h);
            Rgb c=mix(body*1.12f,body*0.84f,t)+Rgb{1.2f,1.2f,1.2f}*speckle(x,y);
            c=mix(c*0.7f,c,clamp01(-dp(x,y)/2.2f));
            return heldAt(x) ? c*0.82f : c;
        });
        canvas.paint(pill.x,pill.y,pill.x+pill.w,pill.y+pill.h*0.5f,[&](float x,float y) {
            return canvas.edge(std::fabs(dp(x,y)+1.1f)-0.35f)*(heldAt(x) ? 0.15f : 0.6f);
        },[](float,float,Rgb) {return Rgb{252,253,255};});
        const float cy=pill.y+pill.h*0.5f;
        paintClieTjArrow(canvas,pill.x+13.5f,cy+(leftHeld ? 0.6f : 0),-1,4.5f,leftHeld ? Rgb{96,98,104} : Rgb{118,121,128});
        paintClieTjArrow(canvas,pill.x+pill.w-13.5f,cy+(rightHeld ? 0.6f : 0),1,4.5f,rightHeld ? Rgb{96,98,104} : Rgb{118,121,128});
        paintClieTjBarrel(canvas,profile,shifted(clieTj25Barrel),pressed);
        return;
    }

    // TJ27 and TJ37: each pair of keys is one chrome bar in a dark groove, split at its middle, the
    // icons printed above.
    const Rgb ink=profile.style==DeviceControlStyle::tj27 ? Rgb{44,45,48} : Rgb{74,76,82};
    for(int pair=0;pair<2;++pair) {
        const SDL_Rect a=shifted(profile.buttons[pair*2].bounds),b=shifted(profile.buttons[pair*2+1].bounds);
        const SDL_Rect bar{a.x,a.y,b.x+b.w-a.x,a.h};
        const SDL_Rect rod{bar.x+3,bar.y+4,bar.w-6,bar.h-8};
        auto dg=[&](float x,float y) {return deviceRoundedDistance(bar,bar.h*0.5f,x,y);};
        canvas.paint(bar.x-4,bar.y-4,bar.x+bar.w+4,bar.y+bar.h+5,[&](float x,float y) {
            return canvas.edge(std::fabs(dg(x,y)-1.3f)-0.6f)*clamp01(0.15f+(y-bar.y)/bar.h)*0.85f;
        },[](float,float,Rgb) {return Rgb{244,245,248};});
        canvas.paint(bar.x-1,bar.y-1,bar.x+bar.w+1,bar.y+bar.h+1,[&](float x,float y) {return canvas.edge(dg(x,y));},
                     [&](float,float y,Rgb) {return mix(Rgb{30,31,34},Rgb{58,60,64},clamp01((y-bar.y)/bar.h));});
        const float mid=b.x;
        for(int k=0;k<2;++k) {
            const auto& key=profile.buttons[pair*2+k];
            const bool held=down(key.key);
            const float sink=held ? 0.6f : 0;
            const float kx0=k==0 ? rod.x : mid+0.6f,kx1=k==0 ? mid-0.6f : rod.x+rod.w;
            auto dr=[&](float x,float y) {
                return std::max(deviceRoundedDistance(rod,rod.h*0.5f,x,y-sink),std::max(kx0-x,x-kx1));
            };
            canvas.paint(kx0-1,rod.y-1,kx1+1,rod.y+rod.h+2,[&](float x,float y) {return canvas.edge(dr(x,y));},
                         [&](float x,float y,Rgb) {
                const float v=(y-sink-rod.y)/rod.h;
                // Chrome rod: a bright band over its upper middle, a dark band under it, lit below.
                const float lit=std::exp(-std::pow((v-0.32f)/0.16f,2.f))+0.45f*std::exp(-std::pow((v-0.9f)/0.12f,2.f));
                Rgb c=mix(Rgb{70,72,78},Rgb{246,247,250},clamp01(lit));
                c=c+Rgb{1.5f,1.5f,1.5f}*speckle(x,y);
                return held ? c*0.72f : c;
            });
            // A small dimple at the key's middle.
            const float dx=(kx0+kx1)*0.5f,dy=rod.y+rod.h*0.5f+sink;
            canvas.paint(dx-3,dy-3,dx+3,dy+3,[&](float x,float y) {return canvas.edge(std::hypot(x-dx,y-dy)-1.3f)*0.8f;},
                         [&](float,float,Rgb) {return held ? Rgb{30,31,34} : Rgb{60,62,68};});
            // Its icon printed on the body above the bar.
            const float ix=ox+key.bounds.x+key.bounds.w*0.5f,iy=key.bounds.y-13,s=0.72f;
            canvas.paint(ix-10,iy-10,ix+10,iy+10,[&](float x,float y) {
                return canvas.edge(iconDistance(key.icon,(x-ix)/s,(y-iy)/s)*s-0.5f*s);
            },[&](float,float,Rgb) {return ink;});
        }
    }
    // The dark oval ring.
    const SDL_Rect ring=shifted(clieTj37Ring);
    auto dRing=[&](float x,float y) {return deviceRoundedDistance(ring,ring.w*0.45f,x,y);};
    canvas.paint(ring.x-4,ring.y-4,ring.x+ring.w+4,ring.y+ring.h+5,[&](float x,float y) {
        return canvas.edge(std::fabs(dRing(x,y)-1.4f)-0.7f)*clamp01(0.1f+(y-ring.y)/ring.h)*0.85f;
    },[](float,float,Rgb) {return Rgb{244,245,248};});
    canvas.paint(ring.x-1,ring.y-1,ring.x+ring.w+1,ring.y+ring.h+1,[&](float x,float y) {return canvas.edge(dRing(x,y));},
                 [&](float x,float y,Rgb) {
        // Lit from above: lighter over its upper half, a soft lit band just inside the edge.
        const float t=clamp01((y-ring.y)/ring.h);
        Rgb c=mix(Rgb{104,106,112},Rgb{62,64,69},t)+Rgb{1.2f,1.2f,1.2f}*speckle(x,y);
        c=c+Rgb{30,30,32}*clamp01(1-std::fabs(dRing(x,y)+3.5f)/2.5f)*(1-t);
        return c;
    });
    canvas.paint(ring.x-1,ring.y-1,ring.x+ring.w+1,ring.y+ring.h+1,
                 [&](float x,float y) {return canvas.edge(std::fabs(dRing(x,y)+0.3f)-0.5f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{38,39,42};});
    // The square arrow keys: glossy black in a dark bezel.
    for(int i=4;i<6;++i) {
        const auto& b=profile.buttons[i];
        const SDL_Rect r=shifted(b.bounds);
        const SDL_Rect bezel{r.x-3,r.y-3,r.w+6,r.h+6};
        auto dz=[&](float x,float y) {return deviceRoundedDistance(bezel,b.corner+3,x,y);};
        canvas.paint(bezel.x-3,bezel.y-3,bezel.x+bezel.w+3,bezel.y+bezel.h+4,[&](float x,float y) {
            return canvas.edge(std::fabs(dz(x,y)-1.2f)-0.6f)*clamp01(0.1f+(y-bezel.y)/bezel.h)*0.8f;
        },[](float,float,Rgb) {return Rgb{214,216,220};});
        canvas.paint(bezel.x-1,bezel.y-1,bezel.x+bezel.w+1,bezel.y+bezel.h+1,[&](float x,float y) {return canvas.edge(dz(x,y));},
                     [](float,float,Rgb) {return Rgb{26,27,30};});
        const bool held=down(b.key);
        const float sink=held ? 0.6f : 0;
        auto dk=[&](float x,float y) {return deviceRoundedDistance(r,b.corner,x,y-sink);};
        canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+2,[&](float x,float y) {return canvas.edge(dk(x,y));},[&](float,float y,Rgb) {
            const float t=clamp01((y-sink-r.y)/r.h);
            Rgb c=mix(Rgb{66,68,74},Rgb{14,14,16},std::sqrt(t));
            return held ? c*0.6f : c;
        });
        canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h*0.5f,[&](float x,float y) {
            return canvas.edge(std::fabs(dk(x,y)+1)-0.35f)*(held ? 0.15f : 0.55f);
        },[](float,float,Rgb) {return Rgb{220,222,228};});
        paintClieTjArrow(canvas,r.x+r.w*0.5f,r.y+r.h*0.5f+sink,b.key==keyIdLeft ? -1.f : 1.f,5,
                         held ? Rgb{110,112,118} : Rgb{168,170,176});
    }
    // The barrel's slot, lit along its lower rim.
    const SDL_Rect barrel=shifted(clieTj37Barrel);
    const SDL_Rect slot{barrel.x-3,barrel.y-3,barrel.w+6,barrel.h+6};
    canvas.paint(slot.x-3,slot.y-3,slot.x+slot.w+3,slot.y+slot.h+4,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(slot,4,x,y)-1.1f)-0.6f)*clamp01((y-slot.y)/slot.h)*0.7f;
    },[](float,float,Rgb) {return Rgb{170,172,178};});
    canvas.paint(slot.x-1,slot.y-1,slot.x+slot.w+1,slot.y+slot.h+1,
                 [&](float x,float y) {return canvas.edge(deviceRoundedDistance(slot,4,x,y));},
                 [](float,float,Rgb) {return Rgb{20,20,22};});
    paintClieTjBarrel(canvas,profile,barrel,pressed);
}

// What's printed on each HP 360LX key, in hp360lxKey and profile order (US layout): the face, the shifted
// character above it, the number-pad digit in a small dark box at its upper right, a drawn mark,
// the key's colour and the face's ink where it isn't the key's usual one.
enum class LxMark { none, backspace, shift, caps, up, down, left, right, window, sun, on, homing };
enum class LxKey { light, dark, teal };
enum class LxInk { plain, blue, orange };
struct Hp360lxLegend {
    const char* face; const char* upper; const char* pad; LxMark mark; LxKey colour; LxInk ink{LxInk::plain};
};
const Hp360lxLegend hp360lxLegends[64]={
    {"ESC","","",LxMark::none,LxKey::dark},{"1","!","",LxMark::none,LxKey::light},
    {"2","@","",LxMark::none,LxKey::light},{"3","#","",LxMark::none,LxKey::light},
    {"4","$","",LxMark::none,LxKey::light},{"5","%","",LxMark::none,LxKey::light},
    {"6","^","",LxMark::none,LxKey::light},{"7","&","7",LxMark::none,LxKey::light},
    {"8","*","8",LxMark::none,LxKey::light},{"9","(","9",LxMark::none,LxKey::light},
    {"0",")","",LxMark::none,LxKey::light},{"-","_","",LxMark::none,LxKey::light},
    {"=","+","",LxMark::none,LxKey::light},{"","","",LxMark::backspace,LxKey::dark},
    {"`","~","",LxMark::none,LxKey::light},{"Q","","",LxMark::none,LxKey::light},
    {"W","","",LxMark::none,LxKey::light},{"E","","",LxMark::none,LxKey::light},
    {"R","","",LxMark::none,LxKey::light},{"T","","",LxMark::none,LxKey::light},
    {"Y","","",LxMark::none,LxKey::light},{"U","","4",LxMark::none,LxKey::light},
    {"I","","5",LxMark::none,LxKey::light},{"O","","6",LxMark::none,LxKey::light},
    {"P","","",LxMark::none,LxKey::light},{"[","{","",LxMark::none,LxKey::light},
    {"]","}","",LxMark::none,LxKey::light},{"\\","|","",LxMark::none,LxKey::light},
    {"TAB","","",LxMark::none,LxKey::dark},{"A","","",LxMark::none,LxKey::light},
    {"S","","",LxMark::none,LxKey::light},{"D","","",LxMark::none,LxKey::light},
    {"F","","",LxMark::homing,LxKey::light},{"G","","",LxMark::none,LxKey::light},
    {"H","","",LxMark::none,LxKey::light},{"J","","1",LxMark::homing,LxKey::light},
    {"K","","2",LxMark::none,LxKey::light},{"L","","3",LxMark::none,LxKey::light},
    {";",":","",LxMark::none,LxKey::light},{"'","\"","",LxMark::none,LxKey::light},
    {"ENTER","","",LxMark::none,LxKey::dark},
    {"","","",LxMark::shift,LxKey::dark},{"Z","","",LxMark::none,LxKey::light},
    {"X","","",LxMark::none,LxKey::light},{"C","","",LxMark::none,LxKey::light},
    {"V","","",LxMark::none,LxKey::light},{"B","","",LxMark::none,LxKey::light},
    {"N","","",LxMark::none,LxKey::light},{"M","","0",LxMark::none,LxKey::light},
    {",","<","",LxMark::none,LxKey::light},{".",">","",LxMark::none,LxKey::light},
    {"/","?","",LxMark::none,LxKey::light},{"","","",LxMark::up,LxKey::dark},
    {"","","",LxMark::caps,LxKey::dark},
    {"CTRL","","",LxMark::none,LxKey::dark},{"","","",LxMark::window,LxKey::dark},
    {"ALT","","",LxMark::none,LxKey::dark,LxInk::blue},{"","","",LxMark::sun,LxKey::teal},
    {"","","",LxMark::on,LxKey::light},{"Fn","","",LxMark::none,LxKey::dark,LxInk::orange},
    {"DEL","","",LxMark::none,LxKey::dark},{"","","",LxMark::left,LxKey::dark},
    {"","","",LxMark::down,LxKey::dark},{"","","",LxMark::right,LxKey::dark},
};

// HP 360LX: a slate grey clamshell. A thin stylised join under the LCD: the lid's edge and a slim
// hinge barrel with the pen's ends either side of it. Then the base: the keyboard well with a thin
// rim, light grey keys with dark italic legends, slate modifiers with a pale edge and white
// legends, the teal backlight key, number-pad digits in small dark boxes, the Fn functions printed
// in blue and orange round the keys, and the front lip curving down to the latch in the middle.
// The whole strip is the keyboard, so nothing is drawn with it hidden.
void paintHp360lxControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                          const DeviceControlView& view) {
    if(!view.keyboard)return;
    const float H=profile.height;
    const float W=width;
    const int ox=(width-profile.width)/2;
    const float L=ox,R=ox+profile.width,cx=(L+R)*0.5f;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    const Rgb body{60,65,74};
    auto grain=[&](float x,float y) {return Rgb{3,3,3}*speckle(x,y);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{16,16,18};});

    // The base behind and below the hinge, its front lip curving down to the latch in the middle.
    const float baseTop=4,lip=250,front=259,bump=7;
    auto baseDistance=[&](float x,float y) {
        const SDL_Rect r{int(L),int(baseTop),profile.width,int(front-baseTop)};
        const float d=deviceRoundedDistance(r,28,x,y);
        // A shallow curve below the lip's middle, blended in.
        const float e=std::max(std::fabs(x-cx)-50,0.f)/40,curve=front+bump*(1-std::min(1.f,e*e))-y;
        return std::min(d,std::max(-curve,std::fabs(x-cx)-94));
    };
    canvas.paint(L,0,R,H,[&](float x,float y) {return canvas.edge(std::min(baseDistance(x,y),std::max(y-6,std::max(L-x,x-R))));},
                 [&](float x,float y,Rgb) {
        if(y>lip)return body*(0.74f-0.08f*clamp01((y-lip)/10))+grain(x,y);
        return body*(0.86f+0.08f*clamp01((y-baseTop)/120))+grain(x,y);
    });
    canvas.paint(L,lip-1,R,lip+2,[&](float x,float y) {
        return canvas.edge(std::fabs(y-lip-0.3f)-0.5f)*0.55f*canvas.edge(baseDistance(x,y)+4);
    },[](float,float,Rgb) {return Rgb{116,122,132};});
    const SDL_Rect latch{int(cx-15),int(front),30,5};
    canvas.paint(latch.x-1,latch.y-1,latch.x+latch.w+1,latch.y+latch.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(latch,1.2f,x,y));
    },[](float,float,Rgb) {return Rgb{14,14,16};});

    // The lid's edge: a dark line under the LCD over a thin slate band.
    canvas.paint(L,0,R,5,[&](float,float y) {return canvas.edge(y-4);},
                 [&](float x,float y,Rgb) {return body*(1.06f-0.1f*clamp01(y/4))+grain(x,y);});
    canvas.paint(L,0,R,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{22,24,28};});
    // The slim hinge barrel and the pen's ends either side of it, shaded as cylinders, with their
    // shadow on the base.
    const float c0=3,c1=13;
    canvas.paint(L+30,c1-2,R-30,c1+4,[&](float x,float y) {
        return canvas.edge(std::max(y-c1-2.5f,std::fabs(x-cx)-276))*0.5f*clamp01((y-c1+2)/3);
    },[](float,float,Rgb) {return Rgb{14,15,18};});
    auto cylinder=[&](float top,float bottom,float x,float y,Rgb base) {
        const float t=clamp01((y-top)/(bottom-top));
        return base*(0.45f+0.7f*std::pow(std::sin(t*3.14159265f),0.7f)-0.25f*t+0.18f*clamp01(1-std::fabs(t-0.28f)*6))+grain(x,y);
    };
    for(int side:{-1,1}) {
        // The pen's end: rounded at the outside, butting against the barrel.
        const float p0=4,p1=12,inner=cx+side*222.f,outer=cx+side*286.f;
        const SDL_Rect pen{int(std::min(inner,outer)),int(p0),int(std::fabs(outer-inner)),int(p1-p0)};
        auto pd=[&](float x,float y) {
            const float tip=deviceRoundedDistance(pen,4,x,y);
            const float flat=box(x,y,pen.x,pen.y,pen.x+pen.w,pen.y+pen.h);
            return side*(x-cx-side*254.f)<0 ? flat : tip;
        };
        canvas.paint(pen.x-1,p0-1,pen.x+pen.w+1,p1+1,[&](float x,float y) {return canvas.edge(pd(x,y));},
                     [&](float x,float y,Rgb) {return cylinder(p0,p1,x,y,Rgb{74,78,82});});
    }
    const SDL_Rect barrel{int(cx-224),int(c0),448,int(c1-c0)};
    canvas.paint(barrel.x-1,c0-1,barrel.x+barrel.w+1,c1+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(barrel,3,x,y));
    },[&](float x,float y,Rgb) {return cylinder(c0,c1,x,y,body);});
    for(float bx:{float(barrel.x),float(barrel.x+barrel.w)})
        canvas.paint(bx-1.5f,c0,bx+1.5f,c1,[&](float x,float y) {
            return canvas.edge(std::fabs(x-bx)-0.5f)*canvas.edge(deviceRoundedDistance(barrel,3,x,y)+0.5f)*0.7f;
        },[](float,float,Rgb) {return Rgb{20,22,26};});

    // The keyboard well: a thin rim, lit along its lower edge, round a slightly lighter panel.
    const SDL_Rect well=shifted({12,18,616,222});
    auto wd=[&](float x,float y) {return deviceRoundedDistance(well,12,x,y);};
    canvas.paint(well.x-2,well.y-2,well.x+well.w+2,well.y+well.h+2,[&](float x,float y) {return canvas.edge(wd(x,y)-1.4f);},
                 [&](float x,float y,Rgb) {
        const float t=clamp01((y-well.y)/well.h);
        return mix(Rgb{24,26,30},Rgb{118,124,134},clamp01(t*1.4f-0.2f))+grain(x,y);
    });
    canvas.paint(well.x,well.y,well.x+well.w,well.y+well.h,[&](float x,float y) {return canvas.edge(wd(x,y));},
                 [&](float x,float y,Rgb) {
        Rgb c=body*(1.08f-0.14f*clamp01((y-well.y)/well.h))+grain(x,y);
        return c*(1-0.3f*clamp01(1-(y-well.y)/4.f));
    });

    const Rgb ink{34,36,42},white{236,238,240},blue{104,138,228},orange{226,142,52};
    const Rgb printBlue{88,124,220};
    const SilverKeyLook light{Rgb{34,37,43},Rgb{210,212,208},Rgb{174,177,175},Rgb{6,6,6},Rgb{84,90,100},ink,ink,
                              0.9f,0.74f,0.1f};
    const SilverKeyLook dark{Rgb{18,20,24},Rgb{104,114,128},Rgb{74,82,96},Rgb{6,6,8},Rgb{84,90,100},white,white,
                             0.9f,0.72f,0.1f};
    const SilverKeyLook teal{Rgb{14,20,20},Rgb{44,170,150},Rgb{18,124,108},Rgb{8,10,10},Rgb{84,90,100},white,white,
                             0.9f,0.72f,0.1f};
    // Italic text in the keyboard's font: slant leans the top right; gx is the line's centre.
    auto text=[&](const char* t,float gx,float gy,float size,float weight,Rgb colour,float slant=0.22f) {
        const float hw=tg50TextWidth(t,size)*0.5f+2+slant*4*size;
        canvas.paint(gx-hw,gy-2*size-1,gx+hw,gy+8*size+1,[&](float x,float y) {
            return canvas.edge(tg50TextDistance(t,x-gx+slant*(y-gy-3*size),y-gy,size)-weight);
        },[&](float,float,Rgb) {return colour;});
    };
    auto mark=[&](float gx,float gy,float reach,Rgb colour,auto distance) {
        canvas.paint(gx-reach,gy-reach,gx+reach,gy+reach,[&](float x,float y) {
            return canvas.edge(distance(x-gx,y-gy));
        },[&](float,float,Rgb) {return colour;});
    };
    // A filled triangle pointing along (dx,dy).
    auto arrow=[&](float u,float v,float dx,float dy) {
        const float a=u*dx+v*dy,b=-u*dy+v*dx;
        return std::max(-a-3.4f,a*0.62f+std::fabs(b)*0.8f-2.1f);
    };
    // Shift's outlined up arrow.
    auto shiftArrow=[&](float u,float v) {
        const std::array<std::array<float,2>,7> a{{{0,-5.6f},{6.4f,0.2f},{2.6f,0.2f},{2.6f,5},{-2.6f,5},{-2.6f,0.2f},{-6.4f,0.2f}}};
        return std::fabs(polygon(u,v,a))-0.6f;
    };
    std::vector<std::pair<SDL_Rect,int>> keys;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::keyboard || i>=size_t(hp360lxKeyCount))continue;
        const int index=int(i);
        const SDL_Rect r=shifted(b.bounds);
        keys.push_back({r,index});
        const auto& legend=hp360lxLegends[index];
        const auto& look=legend.colour==LxKey::dark ? dark : legend.colour==LxKey::teal ? teal : light;
        const bool held=down(b.key);
        const float kc=deviceButtonCorner(profile,b);
        // A soft shadow below the key on the panel.
        canvas.paint(r.x-2,r.y,r.x+r.w+2,r.y+r.h+4,[&](float x,float y) {
            return clamp01(0.5f-deviceRoundedDistance(r,kc,x,y-1.8f)/2.2f)*0.5f;
        },[](float,float,Rgb) {return Rgb{12,13,16};});
        paintSilverKey(canvas,r,kc,held,b.icon,1,look,false);
        const float sink=held ? 0.7f : 0,kx=r.x+r.w*0.5f,ky=r.y+r.h*0.5f+sink;
        if(legend.colour!=LxKey::light) {
            // The modifiers' pale moulded edge, widest along the bottom.
            canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+2,[&](float x,float y) {
                const float d=deviceRoundedDistance(r,kc,x,y-sink),t=clamp01((y-r.y)/r.h);
                return canvas.edge(std::fabs(d+1.1f+0.5f*t)-0.7f-0.5f*t)*(held ? 0.35f : 0.6f);
            },[](float,float,Rgb) {return Rgb{164,172,182};});
        }
        Rgb face=legend.ink==LxInk::blue ? blue : legend.ink==LxInk::orange ? orange*0.85f : look.ink;
        if(held)face=face*0.8f+look.faceBottom*0.2f;
        const float dx=*legend.pad ? -5 : -1.5f;
        if(*legend.upper) {
            text(legend.upper,kx-5,r.y+3.6f+sink,1.15f,0.68f,face);
            text(legend.face,kx-5,r.y+14.6f+sink,1.15f,0.72f,face);
        } else if(std::strlen(legend.face)>1) {
            text(legend.face,kx,ky-3.3f,1.1f,0.66f,face);
        } else if(*legend.face) {
            text(legend.face,kx+dx,ky-5.2f,1.75f,0.95f,face);
        }
        if(*legend.pad) {
            // The number pad digit: light on a small dark box at the upper right.
            const SDL_Rect tag{int(r.x+r.w-12),int(r.y+3+sink),9,8};
            canvas.paint(tag.x-1,tag.y-1,tag.x+tag.w+1,tag.y+tag.h+1,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(tag,1.5f,x,y));
            },[&](float,float,Rgb) {return held ? Rgb{80,86,96} : Rgb{96,102,112};});
            text(legend.pad,tag.x+tag.w*0.5f,tag.y+1.6f,0.8f,0.4f,Rgb{230,232,234},0.15f);
        }
        switch(legend.mark) {
            case LxMark::backspace:
                mark(kx,ky,10,face,[&](float u,float v) {
                    return std::min(box(u,v,-1,-1.6f,6.5f,1.6f)-0.2f,arrow(u+4,v,-1,0));
                });
                break;
            case LxMark::shift: mark(kx,ky+0.4f,12,face,[&](float u,float v) {return shiftArrow(u/1.35f,v/1.35f)*1.35f;});break;
            case LxMark::caps:
                text("CAPS",kx,r.y+3+sink,0.72f,0.38f,face,0.1f);
                mark(kx,ky+4.4f,7,face,[&](float u,float v) {return shiftArrow(u*1.45f,v*1.45f)/1.45f;});
                break;
            case LxMark::up: mark(kx,ky,7,face,[&](float u,float v) {return arrow(u,v,0,-1);});break;
            case LxMark::down: mark(kx,ky,7,face,[&](float u,float v) {return arrow(u,v,0,1);});break;
            case LxMark::left: mark(kx,ky,7,face,[&](float u,float v) {return arrow(u,v,-1,0);});break;
            case LxMark::right: mark(kx,ky,7,face,[&](float u,float v) {return arrow(u,v,1,0);});break;
            case LxMark::window:
                // A plain window of four panes.
                mark(kx,ky,8,face,[&](float u,float v) {
                    return std::min({std::fabs(box(u,v,-5.5f,-4.5f,5.5f,4.5f))-0.55f,
                                     std::fabs(u)-0.45f+std::max(0.f,std::fabs(v)-4.5f),
                                     std::fabs(v)-0.45f+std::max(0.f,std::fabs(u)-5.5f)});
                });
                break;
            case LxMark::sun:
                mark(kx,ky,8,face,[&](float u,float v) {
                    float d=std::hypot(u,v)-2.4f;
                    for(int n=0;n<8;++n) {
                        const float c=std::cos(degrees(45*n)),sn=std::sin(degrees(45*n));
                        d=std::min(d,segment(u,v,3.8f*c,3.8f*sn,6.2f*c,6.2f*sn)-0.65f);
                    }
                    return d;
                });
                break;
            case LxMark::on: text("ON",r.x+r.w-14,ky-3.6f,1.2f,0.5f,face);break;
            case LxMark::homing:
                // The small bar that finds F and J by touch.
                mark(kx+dx+(index==32 ? 4.5f : 0),r.y+r.h-5+sink,5,face,[&](float u,float v) {
                    return segment(u,v,-2,0,2,0)-0.6f;
                });
                break;
            default: break;
        }
    }

    // Printed on the panel: the model number at the top right, the orange pound over 3, Num Lock
    // under Ctrl and Off under the space bar, Contrast over < and >, and the blue PgUp, Home,
    // PgDn and End over the arrows.
    auto keyRect=[&](int index) {
        for(const auto& k:keys)if(k.second==index)return k.first;
        return SDL_Rect{0,0,0,0};
    };
    {
        // Letter-spaced, upright and right-aligned to the keys.
        const char* model="360LX";
        const float size=1.0f,gap=1.6f;
        float w=0;
        for(const char* c=model;*c;++c) {
            const char one[2]={*c,0};
            w+=tg50TextWidth(one,size)+(c[1] ? gap+1.8f*size : 0);
        }
        float x=L+612-w;
        for(const char* c=model;*c;++c) {
            const char one[2]={*c,0};
            const float cw=tg50TextWidth(one,size);
            text(one,x+cw*0.5f,22,size,0.5f,Rgb{176,182,192},0);
            x+=cw+gap+1.8f*size;
        }
    }
    auto above=[&](int index,const char* t,Rgb colour) {
        const SDL_Rect r=keyRect(index);
        if(r.w)text(t,r.x+r.w*0.5f,r.y-8.2f,0.72f,0.4f,colour,0.12f);
    };
    {
        const SDL_Rect r=keyRect(3);
        if(r.w)mark(r.x+r.w*0.5f-2,r.y-6,5,orange,[&](float u,float v) {
            u*=0.8f;v*=0.8f;
            return (std::min({segment(u,v,-0.6f,-1.4f,-0.6f,2.2f),segment(u,v,-0.6f,-1.4f,0.2f,-2.2f),
                              segment(u,v,0.2f,-2.2f,1.2f,-1.8f),segment(u,v,-1.6f,0.4f,0.8f,0.4f),
                              segment(u,v,-1.8f,2.2f,1.6f,2.2f)})-0.38f)/0.8f;
        });
    }
    above(52,"PGUP",printBlue);above(61,"HOME",printBlue);above(62,"PGDN",printBlue);above(63,"END",printBlue);
    {
        const SDL_Rect a=keyRect(49),b=keyRect(50);
        if(a.w && b.w) {
            const float y=a.y-4.2f,x0=a.x+3,x1=b.x+b.w-3,mid=(x0+x1)*0.5f;
            const char* label="- Contrast +";
            text(label,mid,y-4.4f,0.66f,0.36f,printBlue,0.15f);
            const float half=(x1-x0)*0.5f,gap=tg50TextWidth(label,0.66f)*0.5f+2;
            mark(mid,y,half+1,printBlue,[&](float u,float v) {
                return std::min({segment(u,v,-half,-2,-gap,-2),segment(u,v,gap,-2,half,-2),
                                 segment(u,v,-half,-2,-half,1),segment(u,v,half,-2,half,1)})-0.4f;
            });
        }
    }
    {
        const SDL_Rect ctrl=keyRect(54),space=keyRect(58);
        if(ctrl.w)text("Num Lock",ctrl.x+ctrl.w*0.5f,ctrl.y+ctrl.h+3,0.78f,0.42f,orange);
        if(space.w)text("OFF",space.x+space.w-14,space.y+space.h+3,0.9f,0.48f,orange);
    }
}

// Zire 31: metallic blue body with a raised panel holding the keys, dark blue-grey app keys with
// light icons, a black five-way and a small power key with a green light above it.
void paintZire31Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[&](float,float) {return 1.f;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // Pale periwinkle body, lit from above.
    const Rgb body{104,134,180};
    canvas.paint(0,0,W,H,all,[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.08f,body*0.78f,std::pow(y/H,1.1f));
        c=c+Rgb{3,3,4}*std::sin(y*7.9f+std::sin(x*0.27f)*0.8f);
        const float t=std::fabs(x-W*0.5f)/(W*0.5f);
        return c*(1-0.18f*t*t);
    });
    // Lower edge of the silkscreen's frame.
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.4f);},[](float,float,Rgb) {return Rgb{24,30,44};});
    canvas.paint(0,0,W,6,[&](float,float y) {return canvas.edge(std::fabs(y-2.8f)-0.8f)*0.7f;},
                 [](float,float,Rgb) {return Rgb{182,202,232};});
    // The raised panel round the keys: a shadow, a lighter top edge and a gently lit face.
    const SDL_Rect panel=shifted({37,14,246,104});
    auto dpanel=[&](float x,float y) {return deviceRoundedDistance(panel,40,x,y);};
    canvas.paint(panel.x-4,panel.y-2,panel.x+panel.w+4,panel.y+panel.h+6,[&](float x,float y) {
        return canvas.edge(dpanel(x,y-2.5f)-1)*0.45f;
    },[](float,float,Rgb) {return Rgb{30,40,62};});
    canvas.paint(panel.x-1,panel.y-1,panel.x+panel.w+1,panel.y+panel.h+1,[&](float x,float y) {return canvas.edge(dpanel(x,y));},
                 [&](float x,float y,Rgb) {
        Rgb c=mix(body*1.14f,body*0.88f,clamp01((y-panel.y)/panel.h));
        c=mix(c*1.12f,c,clamp01(-dpanel(x,y)/4));
        return c+Rgb{3,3,4}*std::sin(y*7.9f+std::sin(x*0.27f)*0.8f);
    });
    canvas.paint(panel.x,panel.y,panel.x+panel.w,panel.y+panel.h,[&](float x,float y) {
        return canvas.edge(std::fabs(dpanel(x,y)+1)-0.5f)*clamp01((panel.y+panel.h*0.6f-y)/(panel.h*0.6f));
    },[](float,float,Rgb) {return Rgb{206,222,244};});
    // Large rounded lower corners sweeping into a gently curved bottom, rolling under.
    paintSmoothFoot(canvas,W,H-60,H,12,36,8,Rgb{190,210,240},0.4f);

    // Translucent blue keys in a dark blue groove; held ones sink well in: much darker, a dimmed
    // icon and a shadow under the top edge.
    const SilverKeyLook keys{Rgb{24,34,58},Rgb{118,142,180},Rgb{78,98,134},Rgb{10,10,12},Rgb{176,196,228},
                             Rgb{226,234,246},Rgb{120,130,150},2.2f,0.5f};
    const SilverKeyLook powerLook{Rgb{24,34,58},Rgb{150,170,204},Rgb{92,112,148},Rgb{6,6,8},Rgb{176,196,228},
                                  Rgb{30,36,52},Rgb{24,28,40},1.4f,0.75f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(deviceNavigatorButton(profile,button))continue;
        const SDL_Rect key=shifted(button.bounds);
        const bool power=button.key==keyIdPower;
        const float corner=deviceButtonCorner(profile,key);
        paintSilverKey(canvas,key,corner,down(button.key),button.icon,power ? 0.45f : 1.25f,power ? powerLook : keys,!power);
        if(!power && down(button.key)) {
            canvas.paint(key.x,key.y,key.x+key.w,key.y+key.h,[&](float x,float y) {
                const float d=deviceRoundedDistance(key,corner,x,y);
                if(d>0)return 0.f;
                const float below=deviceRoundedDistance(key,corner,x,y-5);
                return clamp01(below/4)*0.55f+clamp01(1+d/2.5f)*0.35f;
            },[](float,float,Rgb) {return Rgb{4,6,12};});
        }
        if(power) {
            // The green charge light: a short bar in the middle of the key.
            const float lx=key.x+key.w*0.5f,ly0=key.y+key.h*0.5f-7,ly1=key.y+key.h*0.5f+7;
            canvas.paint(lx-4,ly0-4,lx+4,ly1+4,[&](float x,float y) {return canvas.edge(segment(x,y,lx,ly0,lx,ly1)-1.8f);},
                         [](float,float,Rgb) {return Rgb{80,210,104};});
        }
    }
    // Glossy black rounded-square five-way with a dark pill select key in a lit rim.
    if(profile.navigator.w>0)
        paintNavigator(canvas,profile,ox,pressed,{Rgb{6,7,10},Rgb{92,98,112},Rgb{20,21,26},Rgb{24,25,30},
                                                  Rgb{46,48,56},Rgb{160,170,190},7,0.45f,0.3f,0.7f,
                                                  Rgb{4,4,6},Rgb{96,106,128},Rgb{36,40,52},Rgb{214,226,244}});
}

// Palm Z22: white case. Calendar and Contacts are the ends of one long white capsule with the
// oval five-way ring over its middle; the power key sits at the left edge with its green light.
void paintPalmZ22Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height,W=width;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float side=(x-W*0.5f)/(W*0.5f);
        return mix(Rgb{248,248,247},Rgb{226,228,228},std::pow(y/H,1.4f))*(1-0.05f*side*side);
    });
    // The lower lip of the screen's recess: a thin grey bevel rising to the white frame.
    constexpr float bevel=6;
    canvas.paint(0,0,W,bevel,[](float,float) {return 1.f;},[](float,float y,Rgb) {
        return mix(Rgb{150,153,153},Rgb{248,249,247},std::sqrt(y/bevel));
    });
    // Large rounded lower corners sweeping into a gently curved bottom, with a grey edge.
    paintSmoothFoot(canvas,W,H-50,H,8,30,7,Rgb{252,252,252},0.5f);
    const DeviceButton* k1=nullptr;const DeviceButton* k2=nullptr;const DeviceButton* power=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key==keyIdHard1)k1=&b;
        if(b.key==keyIdHard2)k2=&b;
        if(b.key==keyIdPower)power=&b;
    }
    const SilverKeyLook white{Rgb{176,180,184},Rgb{252,252,251},Rgb{228,230,230},Rgb{4,4,4},Rgb{255,255,255},
                              Rgb{150,160,180},Rgb{120,128,146},1.2f,0.8f};
    if(k1 && k2) {
        // The capsule: Calendar's left end to Contacts' right end, behind the five-way.
        const SDL_Rect a=k1->bounds,b=k2->bounds;
        const SDL_Rect cap{a.x+ox,a.y,b.x+b.w-a.x,a.h};
        const float cr=deviceButtonCorner(profile,*k1);
        paintSilverKey(canvas,cap,cr,false,DeviceControlIcon::calendar,1,white,false);
        for(const auto* k:{k1,k2}) {
            SDL_Rect r=k->bounds;r.x+=ox;
            const bool held=down(k->key);
            // The icon sits in the middle of the key's visible part, clear of the ring.
            const float cx=k==k1 ? r.x+r.w*0.44f : r.x+r.w*0.56f,cy=r.y+r.h*0.5f+(held ? 0.7f : 0);
            if(held) {
                canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
                    const float d=deviceRoundedDistance(cap,cr,x,y);
                    return d>0 ? 0.f : 0.3f+0.25f*clamp01(deviceRoundedDistance(cap,cr,x,y-4)/4+1);
                },[](float,float,Rgb) {return Rgb{120,124,128};});
            }
            const Rgb ink=held ? white.inkHeld : white.ink;
            canvas.paint(cx-14,cy-14,cx+14,cy+14,[&](float x,float y) {
                return canvas.edge(iconDistance(k->icon,(x-cx)/1.15f,(y-cy)/1.15f)*1.15f-0.6f);
            },[&](float,float,Rgb) {return ink;});
        }
    }
    if(power) {
        SDL_Rect key=power->bounds;key.x+=ox;
        const bool held=down(keyIdPower);
        paintSilverKey(canvas,key,deviceButtonCorner(profile,*power),held,power->icon,1,white,false);
        const float x=key.x+key.w*0.5f,y=key.y+key.h*0.5f+(held ? 0.7f : 0);
        canvas.paint(x-3,y-8,x+3,y+8,[&](float px,float py) {
            return canvas.edge(segment(px,py,x,y-4,x,y+4)-1.6f);
        },[&](float,float,Rgb) {return held ? Rgb{29,74,60} : Rgb{36,124,88};});
    }
    // White oval ring with a white select key, both in a soft grey outline.
    paintNavigator(canvas,profile,ox,pressed,{Rgb{150,154,156},Rgb{254,254,254},Rgb{214,216,216},Rgb{236,238,238},
                                               Rgb{250,250,250},Rgb{255,255,255},7,0.3f,0.16f,0.74f,
                                               Rgb{168,172,174},Rgb{254,254,253},Rgb{232,234,234},Rgb{255,255,255}});
}

// Pilot: round keys in dark collars, two scroll bars and a teal power key.
void paintPilotControls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    const bool early=profile.style==DeviceControlStyle::pilotEarly;
    const bool personal=profile.style==DeviceControlStyle::pilotPersonal;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[&](float,float) {return 1.f;};
    auto shifted=[&](SDL_Rect r) {r.x+=ox;return r;};
    // Speckled charcoal plastic: the 1000 and 5000 a neutral grey, the Personal a little warmer.
    // Under the keys the front's lower edge sweeps down from under power on the left, runs on
    // level and lifts a little at the right end, over the darker lip of the base.
    const Rgb body=early ? Rgb{66,68,70} : personal ? Rgb{68,65,70} : Rgb{60,62,64};
    const float lip=12, curve=24;
    auto smooth=[](float a,float b,float v) {const float t=clamp01((v-a)/(b-a));return t*t*(3-2*t);};
    auto seam=[&](float x) {
        const float u=x/width;
        return H-lip-curve*(1-smooth(0.04f,0.55f,u))-5*smooth(0.82f,1,u);
    };
    canvas.paint(0,0,width,H,all,[&](float x,float y,Rgb) {
        Rgb c=mix(body*1.08f,body*0.84f,std::pow(y/H,1.2f))+Rgb{12,12,12}*speckle(x,y);
        if(y>seam(x))c=c*(0.7f-0.12f*clamp01((y-seam(x))/lip));
        const float t=std::fabs(x-width*0.5f)/(width*0.5f);
        return c*(1-0.16f*t*t);
    });
    // The front rolls under along the seam, the base's own lower edge has squarer corners.
    canvas.paint(0,H-lip-curve-12,width,H,[&](float x,float y) {return clamp01((y-seam(x)+6)/6)*float(y<seam(x));},
                 [&](float,float,Rgb c) {return c*0.82f;});
    paintPalmFoot(canvas,width,H-14,H,palmBox(width,H,10),4,Rgb{100,104,104},0.35f);
    canvas.paint(0,H-lip-curve-2,width,H,[&](float x,float y) {return canvas.edge(std::fabs(y-seam(x))-0.6f);},
                 [](float,float,Rgb) {return Rgb{18,19,19};});
    canvas.paint(0,H-lip-curve-2,width,H,[&](float x,float y) {return canvas.edge(std::fabs(y-seam(x)+1.4f)-0.5f)*0.5f;},
                 [](float,float,Rgb) {return Rgb{112,116,114};});
    canvas.paint(0,0,width,3,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{18,19,18};});
    canvas.paint(0,0,width,9,[&](float,float y) {return canvas.edge(std::fabs(y-3.6f)-1.2f)*0.5f;},
                 [](float,float,Rgb) {return Rgb{108,112,110};});

    const SilverKeyLook keyLook{Rgb{14,14,15},Rgb{88,90,92},Rgb{40,42,44},Rgb{14,14,14},Rgb{108,110,112},
                                Rgb{208,212,206},Rgb{150,154,150},1.4f,0.7f,0.3f};
    const SilverKeyLook barLook{Rgb{16,16,17},Rgb{92,94,96},Rgb{54,56,58},Rgb{10,10,10},Rgb{104,106,108},
                                Rgb{196,200,196},Rgb{140,144,140},1.4f,0.72f};
    const DeviceButton* power=nullptr;
    for(size_t i=0;i<profile.count;++i) {
        const auto& button=profile.buttons[i];
        if(button.key==keyIdPower) {power=&button;continue;}
        const SDL_Rect key=shifted(button.bounds);
        const float corner=deviceButtonCorner(profile,button);
        if(button.key==keyIdUp || button.key==keyIdDown) {
            const bool held=down(button.key),up=button.key==keyIdUp;
            paintSilverKey(canvas,key,corner,held,button.icon,1,barLook,false);
            // A small printed triangle pointing up or down.
            const float tx=key.x+key.w*0.5f,ty=key.y+key.h*0.5f+(held ? 0.7f : 0),s=up ? -1 : 1;
            const std::array<std::array<float,2>,3> tri{{{tx-5,ty-2.5f*s},{tx+5,ty-2.5f*s},{tx,ty+3.5f*s}}};
            canvas.paint(tx-7,ty-6,tx+7,ty+6,[&](float x,float y) {return canvas.edge(polygon(x,y,tri));},
                         [&](float,float,Rgb) {return held ? barLook.inkHeld : barLook.ink;});
            continue;
        }
        // The collar is the hit area; the key sits 5 units inside it.
        canvas.paint(key.x-2,key.y-2,key.x+key.w+2,key.y+key.h+3,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(key,corner,x,y));
        },[&](float x,float y,Rgb) {return mix(Rgb{30,31,32},Rgb{18,19,19},clamp01((y-key.y)/key.h))+Rgb{4,4,4}*speckle(x,y);});
        canvas.paint(key.x-2,key.y-2,key.x+key.w+2,key.y+key.h+3,[&](float x,float y) {
            return canvas.edge(std::fabs(deviceRoundedDistance(key,corner,x,y)-0.8f)-0.5f)*clamp01((y-key.y)/key.h-0.2f)*0.7f;
        },[](float,float,Rgb) {return Rgb{106,110,108};});
        paintSilverKey(canvas,key,corner,down(button.key),button.icon,1.05f,keyLook,true,5);
    }
    if(power)paintTealPower(canvas,profile,power,ox,pressed);
}

// iPAQ 210: gloss black with a thin chrome rim round its lower corners, a thin plain band, a
// strip of four flat keys split by seams, each with a lighter lip along its bottom, and a
// polished chrome shield five-way with a recessed select key, over the measured chin.
void paintIpaq210Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float corner=44;
    paintIpaqBody(canvas,width,H,corner,Rgb{30,31,35},Rgb{12,12,15},3);
    {
        const SDL_Rect body{0,-int(corner)-2,width,int(H+corner)+2};
        canvas.paint(0,0,width,H,[&](float x,float y) {
            return canvas.edge(std::fabs(deviceRoundedDistance(body,corner,x,y)+1.4f)-0.9f)*0.8f;
        },[&](float,float y,Rgb) {return mix(Rgb{112,116,124},Rgb{196,200,208},clamp01((y-H*0.5f)/(H*0.5f)));});
    }
    // A soft gloss reflection across the top edge.
    canvas.paint(0,0,width,10,[](float,float) {return 1.f;},[&](float,float y,Rgb c) {
        return c+Rgb{8,8,10}*std::exp(-std::pow((y-3)/3,2.f));
    });
    // The key strip: near black with a lit top edge and a dark lower one.
    const float b0=13,b1=87;
    canvas.paint(0,b0-1,width,b1+1,[&](float,float y) {return canvas.edge(std::fabs(y-(b0+b1)*0.5f)-(b1-b0)*0.5f);},
                 [](float,float,Rgb) {return Rgb{8,8,10};});
    canvas.paint(0,b0-2,width,b0+2,[&](float,float y) {return canvas.edge(std::fabs(y-b0)-0.5f)*0.6f;},
                 [](float,float,Rgb) {return Rgb{78,81,90};});
    canvas.paint(0,b1-2,width,b1+2,[&](float,float y) {return canvas.edge(std::fabs(y-b1)-0.5f)*0.5f;},
                 [](float,float,Rgb) {return Rgb{60,62,70};});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b))continue;
        SDL_Rect r=b.bounds;r.x+=ox;
        const bool held=down(b.key);
        const float corner=deviceButtonCorner(profile,r),sink=held ? 0.8f : 0,lip=r.y+r.h*0.7f;
        auto d=[&](float x,float y) {return deviceRoundedDistance(r,corner,x,y);};
        // Flat face, then a lighter matte lip along the bottom.
        canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+2,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
            Rgb c=y<lip ? mix(Rgb{22,23,27},Rgb{15,16,19},clamp01((y-r.y)/(lip-r.y)))
                        : mix(Rgb{40,41,46},Rgb{32,33,37},clamp01((y-lip)/(r.y+r.h-lip)));
            c=c*(1-0.6f*canvas.edge(std::fabs(y-lip)-0.5f))+Rgb{3,3,3}*speckle(x,y);
            return held ? c*(0.45f+0.15f*clamp01(-d(x,y-2)/4)) : c;
        });
        canvas.paint(r.x,r.y-1,r.x+r.w,r.y+2,[&](float x,float y) {
            return canvas.edge(std::fabs(y-r.y-0.8f)-0.35f)*canvas.edge(d(x,y))*(held ? 0.1f : 0.35f);
        },[](float,float,Rgb) {return Rgb{96,100,110};});
        const Rgb ink=held ? Rgb{92,95,102} : Rgb{206,209,216};
        const float k=1.35f,cx=r.x+r.w*0.5f,cy=r.y+(lip-r.y)*0.5f+sink,reach=11*k;
        canvas.paint(cx-reach,cy-reach,cx+reach,cy+reach,[&](float x,float y) {
            return canvas.edge(iconDistance(b.icon,(x-cx)/k,(y-cy)/k)*k-0.6f*k);
        },[&](float,float,Rgb) {return ink;});
    }
    // The chrome shield: wide, small top corners, a slight taper to big rounded lower corners.
    SDL_Rect n=profile.navigator,sel=profile.select;n.x+=ox;sel.x+=ox;
    const float ncx=n.x+n.w*0.5f,ncy=n.y+n.h*0.5f,topCorner=5,bottomCorner=38,taper=0.04f,rim=11;
    auto shield=[&](float x,float y) {
        const float half=n.w*0.5f*(1-taper*clamp01((y-n.y)/n.h)),r=y<ncy ? topCorner : bottomCorner;
        const float qx=std::fabs(x-ncx)-half+r,qy=std::fabs(y-ncy)-n.h*0.5f+r;
        return std::hypot(std::max(qx,0.f),std::max(qy,0.f))+std::min(std::max(qx,qy),0.f)-r;
    };
    const float x0=n.x-4,y0=n.y-3,x1=n.x+n.w+4,y1=n.y+n.h+6;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return clamp01((2.5f-shield(x,y-2.2f))/5)*0.7f;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(shield(x,y)-1.3f);},
                 [](float,float,Rgb) {return Rgb{4,4,6};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(shield(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-n.y)/n.h),d=shield(x,y),side=std::fabs(x-ncx)/(n.w*0.5f);
        // Polished chrome: bright on top, a darker band across the middle, light again lower down.
        Rgb c=t<0.4f ? mix(Rgb{246,247,250},Rgb{184,187,194},t/0.4f) : mix(Rgb{184,187,194},Rgb{220,222,227},(t-0.4f)/0.6f);
        // The bevelled rim: lit along the top, in shadow down the sides and bright on the bottom lip.
        if(d>-rim) {
            const float lit=y<n.y+rim+2 ? 1.06f : t>0.82f ? 1.02f : 0.68f+0.1f*(1-side)*(x<ncx ? 1.4f : 0.6f);
            c=c*lit;
        }
        c=c*(1-0.35f*canvas.edge(std::fabs(d+rim)-0.4f))*(1-0.3f*clamp01(1+d/1.2f));
        return c*(1-0.5f*navigatorHeld(n,x,y,pressed));
    });
    // A highlight along the top edge and a fine light line inside the rim's crease.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(shield(x,y)+0.8f)-0.35f)*0.7f*clamp01((ncy-y)/(n.h*0.5f))*
               (1-navigatorHeld(n,x,y,pressed)*0.7f);
    },[](float,float,Rgb) {return Rgb{255,255,255};});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(shield(x,y)+rim+1.1f)-0.35f)*0.5f*(1-navigatorHeld(n,x,y,pressed)*0.7f);
    },[](float,float,Rgb) {return Rgb{255,255,255};});
    // Select: a dark recessed rounded rectangle with a lighter inner face low inside it.
    const bool held=down(keyIdSelect);
    const float sc=profile.selectCorner,sink=held ? 1.f : 0;
    auto ds=[&](float x,float y) {return deviceRoundedDistance(sel,sc,x,y);};
    canvas.paint(sel.x-3,sel.y-3,sel.x+sel.w+3,sel.y+sel.h+3,[&](float x,float y) {return canvas.edge(ds(x,y)-1.5f);},
                 [](float,float,Rgb) {return Rgb{70,72,78};});
    canvas.paint(sel.x-3,sel.y-3,sel.x+sel.w+3,sel.y+sel.h+3,[&](float x,float y) {return canvas.edge(ds(x,y));},
                 [&](float,float y,Rgb) {return mix(Rgb{12,12,15},Rgb{30,31,36},clamp01((y-sel.y)/sel.h));});
    // The recess's upper wall catches a crescent of light.
    canvas.paint(sel.x,sel.y,sel.x+sel.w,sel.y+sel.h*0.5f,[&](float x,float y) {
        const float u=(x-sel.x-sel.w*0.5f)/(sel.w*0.36f),v=(y-sel.y-sel.h*0.36f)/(sel.h*0.2f);
        return clamp01(1-std::fabs(std::hypot(u,v)-1)*3)*clamp01(-v)*canvas.edge(ds(x,y)+2)*(held ? 0.2f : 0.7f);
    },[](float,float,Rgb) {return Rgb{214,216,222};});
    const SDL_Rect face{sel.x+5,sel.y+int(sel.h*0.4f),sel.w-10,sel.h-int(sel.h*0.4f)-5};
    auto df=[&](float x,float y) {return deviceRoundedDistance(face,4,x,y-sink);};
    canvas.paint(face.x-1,face.y-1,face.x+face.w+1,face.y+face.h+2,[&](float x,float y) {return canvas.edge(df(x,y));},
                 [&](float,float y,Rgb) {
        const Rgb c=mix(Rgb{214,216,222},Rgb{156,160,168},clamp01((y-face.y-sink)/face.h));
        return held ? c*0.5f : c;
    });
}

// AlphaSmart Dana: black moulded body, dark grey sculpted keys in a near-black well, white
// italic legends with the function layer in yellow. The top row's caps are a lighter grey.
const Rgb danaWhite{236,236,230},danaYellow{238,202,74},danaGlow{226,146,44};

// Distance to italic text from the stroke font, centred on x like tg50TextDistance.
float danaTextDistance(const char* text, float x, float y, float size) {
    return tg50TextDistance(text,x-0.2f*(6*size-y),y,size);
}

void paintDanaKey(Canvas& canvas, const DanaKeyArt& key, bool held) {
    const SDL_Rect& b=key.bounds;
    const SDL_Rect cap{b.x+2,b.y+2,b.w-4,b.h-4};
    const float sink=held ? 1.2f : 0;
    const Rgb skirt=key.topRow ? Rgb{80,84,94} : Rgb{50,52,59};
    const Rgb faceTop=key.topRow ? Rgb{98,102,113} : Rgb{62,64,72};
    const Rgb faceBottom=key.topRow ? Rgb{78,82,92} : Rgb{46,48,55};
    // Cap outline and skirt: the top skirt catches the light, the bottom one is in shadow.
    auto outer=[&](float x,float y) {return deviceRoundedDistance(cap,3.5f,x,y);};
    const SDL_Rect face{cap.x+4,cap.y+int(held ? 2 : 1),cap.w-8,cap.h-int(held ? 4 : 6)};
    auto top=[&](float x,float y) {return deviceRoundedDistance(face,3,x,y-sink*0.4f);};
    canvas.paint(cap.x-1,cap.y-1,cap.x+cap.w+1,cap.y+cap.h+1,[&](float x,float y) {return canvas.edge(outer(x,y));},
                 [&](float x,float y,Rgb) {
        const float down=clamp01((y-cap.y)/cap.h),side=std::fabs(x-cap.x-cap.w*0.5f)/(cap.w*0.5f);
        Rgb c=mix(skirt*1.22f,skirt*0.62f,down)*(1-0.18f*side*side);
        return held ? c*0.62f : c;
    });
    // Top face, slightly dished: brighter at the back, darker towards the typist.
    canvas.paint(face.x-1,face.y-1,face.x+face.w+1,face.y+face.h+2,[&](float x,float y) {return canvas.edge(top(x,y));},
                 [&](float x,float y,Rgb) {
        const float t=clamp01((y-face.y)/face.h);
        const float dish=std::pow(std::fabs(x-face.x-face.w*0.5f)/(face.w*0.5f),2.f);
        Rgb c=mix(faceTop,faceBottom,t)*(0.96f+0.06f*dish)+Rgb{3,3,3}*speckle(x,y);
        // Held: darker, with the well's shadow over its top edge.
        return held ? c*(0.55f+0.12f*clamp01((y-face.y-2)/5)) : c;
    });
    canvas.paint(face.x,face.y-1,face.x+face.w,face.y+3,[&](float x,float y) {
        return canvas.edge(std::fabs(top(x,y)+0.7f)-0.3f)*clamp01((face.y+2-y)/2)*(held ? 0.12f : 0.45f);
    },[](float,float,Rgb) {return Rgb{190,194,206};});

    // Legends glow amber while held, as on the other keyboards; yellow ones stay yellow.
    const Rgb ink=held ? danaGlow : danaWhite,second=held ? danaYellow*0.85f : danaYellow;
    const float fx=face.x+2.5f,fw=face.w-4.f,fy=face.y+sink*0.4f;
    auto text=[&](const char* t,float tx,float ty,float size,Rgb colour,bool centre) {
        // Shrinks to fit the face; centre puts x mid-line, otherwise x is the left edge.
        size=std::min(size,fw/std::max(1.f,tg50TextWidth(t,1)+1.5f));
        const float w=tg50TextWidth(t,size),cx=centre ? tx : tx+w*0.5f;
        const float weight=std::max(0.42f,0.42f*size+0.08f);
        canvas.paint(cx-w*0.5f-3,ty-2*size-1,cx+w*0.5f+3,ty+8*size+1,[&](float x,float y) {
            return canvas.edge(danaTextDistance(t,x-cx,y-ty,size)-weight);
        },[&](float,float,Rgb) {return colour;});
    };
    auto lines=[&](const char* t,float tx,float ty,float size,Rgb colour,bool centre) {
        std::string all(t);size_t at=0;int row=0;
        while(at<=all.size()) {
            const size_t end=std::min(all.find('\n',at),all.size());
            text(all.substr(at,end-at).c_str(),tx,ty+row*8.6f*size,size,colour,centre);
            at=end+1;++row;
        }
    };
    auto shape=[&](auto distance,Rgb colour) {
        canvas.paint(face.x-2,face.y-2,face.x+face.w+2,face.y+face.h+3,[&](float x,float y) {return canvas.edge(distance(x,y));},
                     [&](float,float,Rgb) {return colour;});
    };
    // Thin arrow from (ax,ay) to its head at (hx,hy).
    auto arrow=[&](float ax,float ay,float hx,float hy,float head) {
        const float len=std::hypot(hx-ax,hy-ay),ux=(hx-ax)/len,uy=(hy-ay)/len;
        return [=](float x,float y) {
            float d=segment(x,y,ax,ay,hx,hy);
            d=std::min(d,segment(x,y,hx,hy,hx-ux*head-uy*head*0.6f,hy-uy*head+ux*head*0.6f));
            d=std::min(d,segment(x,y,hx,hy,hx-ux*head+uy*head*0.6f,hy-uy*head-ux*head*0.6f));
            return d-0.5f;
        };
    };
    const float cx=face.x+face.w*0.5f,cy=fy+face.h*0.5f;
    const size_t chars=std::strlen(key.legend);
    if(key.topRow) {
        // Words centred, the function layer on a second line.
        const bool two=*key.second || key.mark==DanaKeyMark::apps;
        const float size=chars<=2 ? 1.0f : 0.62f;
        lines(key.legend,cx,two ? fy+2.4f : cy-3*size,size,ink,true);
        if(*key.second)lines(key.second,cx,fy+10.4f,0.62f,second,true);
    } else if(*key.upper) {
        text(key.upper,fx,fy+2.2f,1.0f,ink,false);
        text(key.legend,fx,fy+15.f,1.0f,ink,false);
    } else if(chars==1) {
        text(key.legend,fx+0.5f,fy+3,1.3f,ink,false);
    } else if(*key.legend) {
        lines(key.legend,fx,fy+2.f,0.66f,ink,false);
    }
    const bool arrowKey=key.mark>=DanaKeyMark::up && key.mark<=DanaKeyMark::right;
    if(!key.topRow && *key.second && !arrowKey) {
        // Function-layer word at the lower right.
        const float size=std::min(0.62f,fw/std::max(1.f,tg50TextWidth(key.second,1)+1.5f));
        text(key.second,face.x+face.w-2-tg50TextWidth(key.second,size)*0.5f,face.y+face.h-6*size-2+sink*0.4f,size,second,true);
    }
    switch(key.mark) {
        case DanaKeyMark::tab:
            shape([&](float x,float y) {
                const float l=fx+1,r=fx+13,a=fy+13,c=fy+17;
                return std::min({arrow(r,a,l,a,2.4f)(x,y),segment(x,y,l-0.6f,a-2.2f,l-0.6f,a+1.6f)-0.5f,
                                 arrow(l,c,r,c,2.4f)(x,y),segment(x,y,r+0.6f,c-1.6f,r+0.6f,c+2.2f)-0.5f});
            },ink);
            break;
        case DanaKeyMark::backspace:
            shape([&](float x,float y) {return arrow(fx+18,fy+15,fx+1,fy+15,2.6f)(x,y);},ink);
            break;
        case DanaKeyMark::enter:
            shape([&](float x,float y) {
                const float l=fx+1,r=fx+15,ay=fy+16;
                return std::min(arrow(r,ay,l,ay,2.6f)(x,y),segment(x,y,r,ay,r,ay-4)-0.5f);
            },ink);
            break;
        case DanaKeyMark::up: case DanaKeyMark::down: case DanaKeyMark::left: case DanaKeyMark::right: {
            // Up has its function word above the arrow, the others below it.
            const bool up=key.mark==DanaKeyMark::up;
            const float size=0.6f,word=up ? fy+2.f : face.y+face.h-6*size-2.5f+sink*0.4f;
            text(key.second,cx,word,size,second,true);
            const float ax=cx,ay=up ? fy+14.5f : fy+6.5f;
            float dx=0,dy=0;
            if(key.mark==DanaKeyMark::up)dy=-1;
            if(key.mark==DanaKeyMark::down)dy=1;
            if(key.mark==DanaKeyMark::left)dx=-1;
            if(key.mark==DanaKeyMark::right)dx=1;
            const float half=dx!=0 ? 6.f : 4.f;
            shape([&](float x,float y) {return arrow(ax-dx*half,ay-dy*half,ax+dx*half,ay+dy*half,2.4f)(x,y);},ink);
            break;
        }
        case DanaKeyMark::command:
            // Command loop sign, then the yellow check.
            shape([&](float x,float y) {
                // Four side lines run on past the square into a loop at each corner.
                const float px=fx+5,py=fy+6,h=1.7f,r=1.3f,e=h+r;
                float d=1e9f;
                for(float k:{-h,h}) {
                    d=std::min({d,segment(x,y,px+k,py-e,px+k,py+e),segment(x,y,px-e,py+k,px+e,py+k)});
                    for(float m:{-e,e})d=std::min(d,ring(x,y,px+(k<0 ? -e : e),py+m,r));
                }
                return d-0.45f;
            },ink);
            shape([&](float x,float y) {
                const float px=fx+18,py=fy+8;
                return std::min(segment(x,y,px-3,py,px-1,py+2.6f),segment(x,y,px-1,py+2.6f,px+3,py-3.4f))-0.55f;
            },second);
            text("cmd",fx,face.y+face.h-6*0.66f-2.5f+sink*0.4f,0.66f,ink,false);
            break;
        case DanaKeyMark::apps: {
            const float k=0.42f,ix=cx,iy=fy+13.5f;
            shape([&](float x,float y) {return iconDistance(DeviceControlIcon::home,(x-ix)/k,(y-iy)/k)*k-0.5f;},second);
            break;
        }
        case DanaKeyMark::none: break;
    }
}

void paintDanaKeyboard(Canvas& canvas, const DanaKeysHeld& held) {
    const auto& art=danaKeyboardArt();
    const float W=art.width,H=art.height;
    // Body: dark slate moulded plastic, lit from above.
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float t=clamp01(y/H),side=std::fabs(x-W*0.5f)/(W*0.5f);
        return mix(Rgb{66,71,88},Rgb{42,46,58},t)*(1-0.1f*side*side)+Rgb{4,4,5}*speckle(x*0.7f,y*0.7f);
    });
    // The LCD bezel's lower edge, and the rounded foot.
    canvas.paint(0,0,W,4,[&](float,float y) {return canvas.edge(y-1.2f);},[](float,float,Rgb) {return Rgb{20,21,26};});
    canvas.paint(0,0,W,5,[&](float,float y) {return canvas.edge(std::fabs(y-2.4f)-0.5f)*0.55f;},[](float,float,Rgb) {return Rgb{120,126,142};});
    canvas.paint(0,H-4,W,H,[&](float,float y) {return canvas.edge(std::fabs(y-H+1.2f)-1.f)*0.7f;},[](float,float,Rgb) {return Rgb{24,26,32};});
    // The front corners rounded off into the window background.
    paintRoundFoot(canvas,0,W,H,8,Rgb{26,26,28},true,true);
    // The well, with a pale lip where the body meets it below.
    const SDL_Rect a=art.well,b=art.arrowWell;
    auto well=[&](float x,float y) {return std::min(deviceRoundedDistance(a,3,x,y),deviceRoundedDistance(b,3,x,y));};
    canvas.paint(0,a.y-3,W,b.y+b.h+3,[&](float x,float y) {
        return canvas.edge(std::fabs(well(x,y)-1.1f)-0.5f)*clamp01((y-a.y)/(b.y+b.h-a.y))*0.5f;
    },[](float,float,Rgb) {return Rgb{118,124,140};});
    canvas.paint(0,a.y-1,W,b.y+b.h+1,[&](float x,float y) {return canvas.edge(well(x,y));},[](float,float,Rgb) {return Rgb{14,15,19};});
    // The recessed body-coloured panels either side of the up arrow.
    for(const SDL_Rect panel : {SDL_Rect{462,208,39,36},SDL_Rect{549,208,39,36}}) {
        canvas.paint(panel.x-1,panel.y-1,panel.x+panel.w+1,panel.y+panel.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(panel,3,x,y));
        },[&](float,float y,Rgb) {
            const float t=clamp01((y-panel.y)/panel.h);
            return mix(Rgb{40,43,54},Rgb{58,62,76},clamp01(t*3));
        });
    }
    for(size_t i=0;i<art.count;++i)paintDanaKey(canvas,art.keys[i],held.Held(i));
}

// Narrows a Zodiac canvas to the patch a stick move changes; false when its stick isn't on it.
bool zodiacStickWindow(Canvas& canvas, const DeviceControlProfile& profile, DeviceControlSection section,
                       float x0, float x1, int screenHeight) {
    constexpr int reach=15;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.icon!=DeviceControlIcon::stick || b.section!=section || b.bounds.x<x0 || b.bounds.x>=x1)continue;
        const auto& r=b.bounds;
        const int y=r.y+(section==DeviceControlSection::around ? deviceAroundTop(profile,b,screenHeight) : 0);
        canvas.window(r.x-reach,y-reach,r.x+r.w+reach,y+r.h+reach+2);
        return canvas.w>0 && canvas.h>0;
    }
    return false;
}

// Tapwave Zodiac: original vector art on a rounded matte charcoal body with a black bezel where it
// meets the LCD. Round power, Function and Home keys, the stick as a dark dimpled knob on a light
// grey collar in a small well that follows the held position, four silver Action keys in a dark
// round recess with coloured dots, speaker slots, and slim trigger tabs and a Bluetooth lamp as
// stand-ins for the keys on the top edge. Paints the body from x0 to x1 and 0 to h and the keys of
// one section authored from x0 to x1, in the section's own units; screenHeight places around
// keys on a panel taller than authored.
float smoothMax(float a, float b, float k) {return 0.5f*(a+b+std::sqrt((a-b)*(a-b)+k*k));}
// Signed distance to one Action key: the part of the recess's quarter facing (ux,uy) inside an
// outer circle and a wider circle further out, kept off the diagonals; rounded tips.
float zodiacActionKey(float x, float y, float cx, float cy, float ux, float uy, float outer) {
    const float inner=outer*0.32f,tip=0.70f;
    const float far=(outer*outer-inner*inner)/(2*(outer*std::cos(tip)-inner)),wide=far-inner;
    const float dx=x-cx,dy=y-cy;
    const float a=std::hypot(dx,dy)-outer;
    const float b=std::hypot(dx-ux*far,dy-uy*far)-wide;
    const float gap=outer*0.07f-std::min(std::fabs(dx+dy),std::fabs(dx-dy))*0.70710678f;
    const float side=-(dx*ux+dy*uy);
    return smoothMax(smoothMax(smoothMax(a,b,3.f),gap,3.f),side,1.f);
}
void paintZodiacControls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                         DeviceStick stick, DeviceControlSection section, float x0, float x1, float h,
                         int screenHeight=0) {
    auto down=[&](KeyId key) {return key!=keyInvalid && (pressed&deviceKeyBit(key))!=0;};
    const bool around=section==DeviceControlSection::around;
    // Around keys below the triggers move down this far on a taller panel, as deviceAroundTop.
    const float top=around ? float(std::max(0,screenHeight*profile.unit-profile.panelHeight)/2) : 0;
    // The body: square where it meets the LCD (past the panel's inner edge, or above the strip),
    // rounded at the outer corners. Around, the right panel is authored from x 150.
    const bool right=around && x0>0;
    const float bezel=3;
    const float bl=around ? (right ? x0-40 : x0) : x0,br=around ? (right ? x1 : x1+40) : x1;
    const float bt=around ? 0 : -40,bb=h;
    // The lower outer corners are the grips' round lobes.
    auto body=[&](float x,float y) {
        const float r=y<(bt+bb)*0.5f ? 26.f : 64.f;
        const SDL_Rect rect{int(bl),int(bt),int(br-bl),int(bb-bt)};
        return deviceRoundedDistance(rect,r,x,y);
    };
    // Distance from the LCD's edge, where the black bezel sits.
    auto fromLcd=[&](float x,float y) {return around ? (right ? x-x0 : x1-x) : y;};
    canvas.paint(x0,0,x1,h,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(x0,0,x1,h,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(Rgb{60,62,67},Rgb{40,41,45},std::pow(clamp01(y/h),1.1f));
        // Matte, falling off towards the rounded outer edge and the bezel.
        c=c*(1-0.28f*clamp01(1+body(x,y)/16))*(1-0.18f*clamp01(1-(fromLcd(x,y)-bezel)/10));
        return c+Rgb{3,3,3}*speckle(x,y);
    });
    // A soft sheen along the outer edge, strongest at the top.
    canvas.paint(x0,0,x1,h,[&](float x,float y) {
        return canvas.edge(std::fabs(body(x,y)+1.4f)-0.6f)*(0.18f+0.25f*clamp01(1-y/h));
    },[](float,float,Rgb) {return Rgb{128,132,140};});
    // The black bezel round the LCD with a faint lip where the body starts.
    canvas.paint(x0,0,x1,h,[&](float x,float y) {return canvas.edge(fromLcd(x,y)-bezel);},
                 [](float,float,Rgb) {return Rgb{6,6,8};});
    canvas.paint(x0,0,x1,h,[&](float x,float y) {return canvas.edge(std::fabs(fromLcd(x,y)-bezel-0.6f)-0.4f)*0.5f;},
                 [](float,float,Rgb) {return Rgb{100,104,112};});
    // Speaker slots: three short slanted slots below the left keys and below the Action keys.
    auto slots=[&](float sx,float sy) {
        for(int i=-1;i<=1;++i) {
            const float ax=sx+i*5.5f+1.3f,ay=sy-5.5f,bx=sx+i*5.5f-1.3f,by=sy+5.5f;
            canvas.paint(sx-12,sy-8,sx+12,sy+9,[&](float x,float y) {return canvas.edge(segment(x,y-0.8f,ax,ay,bx,by)-1.3f)*0.6f;},
                         [](float,float,Rgb) {return Rgb{104,108,116};});
            canvas.paint(sx-12,sy-8,sx+12,sy+9,[&](float x,float y) {return canvas.edge(segment(x,y,ax,ay,bx,by)-1.3f);},
                         [&](float,float y,Rgb) {return mix(Rgb{6,6,8},Rgb{20,21,24},clamp01((y-sy+4)/9));});
        }
    };
    if(around) {if(right) slots(244,246+top); else slots(50,246+top);}
    else {slots(81,182);slots(400,182);}
    // A dark rim and inner shadow round a pressed key, and a light ring just outside it.
    auto pressedRim=[&](float bx0,float by0,float bx1,float by1,auto d) {
        canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(std::fabs(d(x,y)-1.6f)-0.9f)*0.85f;},
                     [](float,float,Rgb) {return Rgb{196,206,222};});
    };
    auto innerShadow=[&](float bx0,float by0,float bx1,float by1,auto d,float strength) {
        canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {
            const float inside=-d(x,y);
            return inside>0 ? clamp01(1-inside/4.5f)*clamp01(0.4f-d(x,y+2.5f)/3)*strength : 0.f;
        },[](float,float,Rgb) {return Rgb{0,0,0};});
    };
    bool recessDone=false;
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=section || b.bounds.x<x0 || b.bounds.x>=x1)continue;
        SDL_Rect r=b.bounds;
        const float dy=around ? float(deviceAroundTop(profile,b,screenHeight)) : 0;
        r.y+=int(dy);
        const float cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f;
        const float bx0=r.x-8,by0=r.y-8,bx1=r.x+r.w+8,by1=r.y+r.h+10;
        const bool held=down(b.key);
        if(b.icon==DeviceControlIcon::stick) {
            const float well=r.w*0.5f,knob=r.w*deviceStickKnob,collar=knob*1.22f,travel=r.w*deviceStickTravel;
            const float kx=cx+stick.x*travel,ky=cy+stick.y*travel;
            // A low raised ring round the well, then the dark well with a lit lower lip.
            canvas.paint(bx0-6,by0-6,bx1+6,by1+6,[&](float x,float y) {
                return clamp01((well+9-std::hypot(x-cx,y-cy-2))/9)*0.35f;
            },[](float,float,Rgb) {return Rgb{0,0,0};});
            canvas.paint(bx0-6,by0-6,bx1+6,by1+6,[&](float x,float y) {
                return canvas.edge(std::fabs(std::hypot(x-cx,y-cy)-well-3)-2.5f)*clamp01((cy-y)/well+0.3f)*0.35f;
            },[](float,float,Rgb) {return Rgb{92,96,104};});
            // The outer part of the well slopes down from the body into the dark middle.
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-well);},
                         [&](float x,float y,Rgb) {
                const float slope=clamp01((std::hypot(x-cx,y-cy)-well*0.8f)/(well*0.2f));
                const Rgb deep=mix(Rgb{10,10,12},Rgb{24,25,28},clamp01((y-r.y)/r.h));
                return mix(deep,mix(Rgb{24,25,28},Rgb{46,48,52},clamp01((y-r.y)/r.h)),slope*slope);
            });
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {
                return canvas.edge(std::fabs(std::hypot(x-cx,y-cy)-well+0.6f)-0.5f)*clamp01((y-cy)/well)*0.8f;
            },[](float,float,Rgb) {return Rgb{110,114,122};});
            // The collar slides with the knob under the well's lip; its shadow first.
            auto inWell=[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-well+0.8f);};
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {
                return clamp01((collar+3-std::hypot(x-kx,y-ky-3))/6)*0.7f*inWell(x,y);
            },[](float,float,Rgb) {return Rgb{0,0,0};});
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(std::hypot(x-kx,y-ky)-collar)*inWell(x,y);},
                         [&](float x,float y,Rgb) {
                // Light grey, lit from the lower right as in the photos' crescent.
                const float t=clamp01(((x-kx)+(y-ky))/(2.4f*collar)+0.5f);
                const Rgb c=mix(Rgb{70,72,78},Rgb{204,206,210},t*t);
                return held ? c*0.75f : c;
            });
            // The knob: dark, slightly domed, with a dimpled face.
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(std::hypot(x-kx,y-ky+0.6f)-knob-0.8f)*0.8f;},
                         [](float,float,Rgb) {return Rgb{14,14,16};});
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(std::hypot(x-kx,y-ky)-knob);},
                         [&](float x,float y,Rgb) {
                const float d=std::hypot(x-kx,y-ky)/knob;
                Rgb c=mix(Rgb{80,82,88},Rgb{44,46,50},clamp01((y-ky+knob)/(2*knob)));
                c=c*(1-0.22f*clamp01(d*d*d));
                // Dimples: one in the middle and two rings on eight spokes.
                float dimple=std::hypot(x-kx,y-ky);
                for(int k=0;k<8;++k) {
                    const float a=degrees(22.5f+45*k),ca=std::cos(a),sa=std::sin(a);
                    for(float ring:{0.36f,0.66f})
                        dimple=std::min(dimple,std::hypot(x-kx-ca*ring*knob,y-ky-sa*ring*knob));
                }
                c=c*(1-0.45f*canvas.edge(dimple-knob*0.055f));
                return held ? c*0.62f : stick.held ? c*0.88f : c;
            });
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {
                return canvas.edge(std::fabs(std::hypot(x-kx,y-ky)-knob*0.93f)-0.45f)*clamp01((ky-y)/knob)*0.45f;
            },[](float,float,Rgb) {return Rgb{150,154,162};});
            continue;
        }
        if(b.icon==DeviceControlIcon::action && b.shape.w>0) {
            const float rx=b.shape.x+b.shape.w*0.5f,ry=b.shape.y+dy+b.shape.h*0.5f,recess=b.shape.w*0.5f;
            const float outer=recess-6;
            const float kx=cx-rx,ky=cy-ry,kl=std::hypot(kx,ky),ux=kx/kl,uy=ky/kl;
            if(!recessDone) {
                recessDone=true;
                const float px0=rx-recess-10,py0=ry-recess-10,px1=rx+recess+10,py1=ry+recess+12;
                // A raised ring round the dark recess, a lit lower lip and a shadow under the top edge.
                canvas.paint(px0,py0,px1,py1,[&](float x,float y) {
                    return canvas.edge(std::fabs(std::hypot(x-rx,y-ry)-recess-3)-2.5f)*clamp01((ry-y)/recess+0.3f)*0.35f;
                },[](float,float,Rgb) {return Rgb{92,96,104};});
                canvas.paint(px0,py0,px1,py1,[&](float x,float y) {return canvas.edge(std::hypot(x-rx,y-ry)-recess);},
                             [&](float,float y,Rgb) {return mix(Rgb{14,14,16},Rgb{30,31,35},clamp01((y-ry+recess)/(2*recess)));});
                canvas.paint(px0,py0,px1,py1,[&](float x,float y) {
                    return canvas.edge(std::fabs(std::hypot(x-rx,y-ry)-recess+0.6f)-0.5f)*clamp01((y-ry)/recess)*0.8f;
                },[](float,float,Rgb) {return Rgb{110,114,122};});
            }
            const float sink=held ? 0.8f : 0;
            auto d=[&](float x,float y) {return zodiacActionKey(x,y-sink,rx,ry,ux,uy,outer);};
            const float ax0=rx-recess,ay0=ry-recess,ax1=rx+recess,ay1=ry+recess;
            // Cast shadow, dark seam, then the silver face: lighter towards the outside with a
            // shaded hollow inside, as on the real keys.
            canvas.paint(ax0,ay0,ax1,ay1,[&](float x,float y) {return clamp01((2-d(x,y-1.8f))/4)*(held ? 0.2f : 0.6f);},
                         [](float,float,Rgb) {return Rgb{0,0,0};});
            canvas.paint(ax0,ay0,ax1,ay1,[&](float x,float y) {return canvas.edge(d(x,y)-1.1f);},
                         [](float,float,Rgb) {return Rgb{8,8,10};});
            canvas.paint(ax0,ay0,ax1,ay1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
                const float along=((x-rx)*ux+(y-ry-sink)*uy)/outer;
                Rgb c=mix(Rgb{150,153,158},Rgb{214,216,220},clamp01((along-0.3f)/0.6f));
                c=c*(1-0.12f*clamp01((y-ry)/outer+0.5f));
                // The hollow: a soft darker band across the key's middle.
                c=c*(1-0.14f*clamp01(1-std::fabs(along-0.52f)/0.18f));
                c=c+Rgb{5,5,5}*speckle(x*1.5f,y*1.5f);
                return held ? c*0.58f : c;
            });
            // A bright edge on the upper side of each key.
            canvas.paint(ax0,ay0,ax1,ay1,[&](float x,float y) {
                return canvas.edge(std::fabs(d(x,y)+0.9f)-0.4f)*clamp01((ry-y)/outer+0.6f)*(held ? 0.1f : 0.55f);
            },[](float,float,Rgb) {return Rgb{244,246,250};});
            if(held) {innerShadow(ax0,ay0,ax1,ay1,d,0.55f);pressedRim(ax0,ay0,ax1,ay1,d);}
            // The coloured dot: blue top, yellow right, green bottom, red left.
            const Rgb dot=b.key==keyIdHard4 ? Rgb{48,72,200} : b.key==keyIdHard2 ? Rgb{214,170,20}
                        : b.key==keyIdHard1 ? Rgb{40,160,70} : Rgb{204,44,40};
            const float dx0=rx+ux*outer*0.6f,dy0=ry+sink+uy*outer*0.6f;
            canvas.paint(dx0-4,dy0-4,dx0+4,dy0+4,[&](float x,float y) {return canvas.edge(std::hypot(x-dx0,y-dy0)-1.9f);},
                         [&](float,float,Rgb) {return held ? dot*0.6f : dot;});
            continue;
        }
        const float corner=deviceButtonCorner(profile,b),sink=held ? 0.8f : 0;
        auto d=[&](float x,float y) {return deviceRoundedDistance(r,corner,x,y);};
        auto dk=[&](float x,float y) {return d(x,y-sink);};
        const bool silver=b.icon==DeviceControlIcon::function;
        const bool round=b.icon!=DeviceControlIcon::trigger;
        // Round keys sit in a shallow dished ring.
        if(round) {
            canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(d(x,y)-3.2f);},
                         [&](float,float y,Rgb) {return mix(Rgb{22,23,26},Rgb{44,46,50},clamp01((y-r.y+3)/(r.h+6)));});
        }
        canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return clamp01((2.5f-d(x,y-1.8f))/5)*(held ? 0.2f : 0.55f);},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(d(x,y)-1.1f);},
                     [](float,float,Rgb) {return Rgb{8,8,10};});
        const Rgb hi=silver ? Rgb{222,224,228} : b.icon==DeviceControlIcon::trigger ? Rgb{88,91,97} : Rgb{86,89,95};
        const Rgb lo=silver ? Rgb{148,151,157} : Rgb{40,42,46};
        canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {return canvas.edge(dk(x,y));},[&](float x,float y,Rgb) {
            Rgb c=mix(hi,lo,clamp01((y-r.y-sink)/r.h));
            if(round) {
                // Slightly domed: a soft spot up and to the left.
                const float g=std::hypot((x-cx+r.w*0.18f)/(r.w*0.36f),(y-cy-sink+r.h*0.2f)/(r.h*0.28f));
                c=c+(silver ? Rgb{24,24,26} : Rgb{22,23,26})*std::pow(clamp01(1-g),2.f);
            }
            return held ? c*0.58f : c;
        });
        canvas.paint(bx0,by0,bx1,by1,[&](float x,float y) {
            return canvas.edge(std::fabs(dk(x,y)+0.8f)-0.35f)*clamp01((cy-y)/(r.h*0.5f))*(held ? 0.1f : 0.5f);
        },[&](float,float,Rgb) {return silver ? Rgb{250,250,252} : Rgb{150,154,162};});
        if(held) {innerShadow(bx0,by0,bx1,by1,dk,0.6f);pressedRim(bx0,by0,bx1,by1,d);}
        const float ix=cx,iy=cy+sink;
        const Rgb ink=held ? Rgb{120,124,132} : Rgb{184,188,196};
        if(b.icon==DeviceControlIcon::function) {
            canvas.paint(ix-4,iy-4,ix+4,iy+4,[&](float x,float y) {return canvas.edge(std::hypot(x-ix,y-iy)-1.9f);},
                         [&](float,float,Rgb) {return held ? Rgb{20,20,22} : Rgb{36,37,40};});
        }
        if(b.icon==DeviceControlIcon::home) {
            // A house outline: a pentagon with a pitched roof.
            const std::array<std::array<float,2>,5> house{{{0,-6.2f},{6,-1.2f},{6,5.6f},{-6,5.6f},{-6,-1.2f}}};
            canvas.paint(ix-10,iy-10,ix+10,iy+10,[&](float x,float y) {
                return canvas.edge(std::fabs(polygon(x-ix,y-iy,house))-0.85f);
            },[&](float,float,Rgb) {return ink;});
        }
        if(b.icon==DeviceControlIcon::power) {
            // The power symbol: a ring open at the top with a bar through the gap.
            canvas.paint(ix-10,iy-10,ix+10,iy+10,[&](float x,float y) {
                const float ring=arc(x,y,ix,iy+0.6f,5.4f,degrees(-50),degrees(230));
                return canvas.edge(std::min(ring,segment(x,y,ix,iy-6.4f,ix,iy-0.4f))-0.85f);
            },[&](float,float,Rgb) {return ink;});
            // The power LED right of the key: green, red or amber with a soft glow, dark grey when off.
            if(stick.lampShown) paintLedLamp(canvas,cx+28,cy,stick.lamp,1);
        }
        if(b.icon==DeviceControlIcon::bluetooth) {
            // A blue lamp in the middle with a soft glow round it.
            const Rgb lamp=held ? Rgb{50,88,170} : Rgb{86,148,255};
            canvas.paint(ix-8,iy-8,ix+8,iy+8,[&](float x,float y) {
                return clamp01(1-std::hypot(x-ix,y-iy)/7)*0.35f;
            },[&](float,float,Rgb) {return lamp;});
            canvas.paint(ix-5,iy-5,ix+5,iy+5,[&](float x,float y) {return canvas.edge(std::hypot(x-ix,y-iy)-3.f);},
                         [&](float,float,Rgb) {return lamp;});
        }
    }
}

// Sharp Zaurus SL-C3000: white keys with navy legends on a brushed silver plate set in from the
// body's edge, blue second legends printed above the keys, a white cursor ring with a blue OK in a
// chrome surround that runs on round Cancel, and five round app keys along the bottom. The hinge
// is a slim chrome strip along the top. The C1000 has dark keys and a navy OK, the C3100 a black
// body with grey keys and a dark ring. The lid's bezel is black with
// grey hard icons; the hinge edge has a ridged roller and small silver OK and Cancel pills.
const Rgb zaurusInk{36,42,62},zaurusBlue{40,84,176},zaurusGlow{226,146,44};

// Filled or stroked glyphs for the app keys and hard icons, about 20 units across, centred.
float zaurusGlyph(ZaurusMark mark, float x, float y) {
    switch(mark) {
        case ZaurusMark::calendar: {
            // A 3x3 grid of small squares.
            float d=1e9f;
            for(int i=-1;i<=1;++i)for(int j=-1;j<=1;++j)
                d=std::min(d,box(x,y,i*6.f-2.2f,j*6.f-2.2f,i*6.f+2.2f,j*6.f+2.2f));
            return d;
        }
        case ZaurusMark::address: {
            const float head=std::hypot(x,y+4.5f)-3.6f;
            const float body=std::max((std::hypot(x/7.5f,(y-7.5f)/6.5f)-1)*6.5f,y-7.5f);
            return std::min(head,body);
        }
        case ZaurusMark::mail:
            return std::min({std::fabs(box(x,y,-9,-6,9,6))-0.9f,segment(x,y,-9,-6,0,1.5f)-0.9f,
                             segment(x,y,9,-6,0,1.5f)-0.9f});
        case ZaurusMark::home: {
            const float house=polygon<5>(x,y,{{{-8,-0.5f},{0,-8.5f},{8,-0.5f},{8,8},{-8,8}}});
            return std::max(house,-box(x,y,-2.2f,2.2f,2.2f,8.5f));
        }
        case ZaurusMark::menu:
            return std::min({box(x,y,-8,-7,4,-4.6f),box(x,y,-8,-1.2f,4,1.2f),box(x,y,-8,4.6f,0,7),
                             polygon<3>(x,y,{{{3,3},{9,6},{3,9}}})});
        case ZaurusMark::dictionary: {
            // An open book, pages meeting at the spine.
            const float l=polygon<4>(x,y,{{{-0.6f,-5},{-9.5f,-7.5f},{-9.5f,6},{-0.6f,8.5f}}});
            const float r=polygon<4>(x,y,{{{0.6f,-5},{9.5f,-7.5f},{9.5f,6},{0.6f,8.5f}}});
            return std::min(std::fabs(l),std::fabs(r))-0.9f;
        }
        default: return 1e9f;
    }
}

// Chinese and Japanese characters come from CjkGlyphs.h: each bitmap is smoothed once, then read
// with bilinear filtering, whose half-way contour is the glyph's outline.
enum class CjkScript { japanese, traditionalChinese };
struct CjkGlyphMap { uint32_t code; float advance; std::vector<float> c; };
template <size_t N>
std::vector<CjkGlyphMap> cjkGlyphMaps(const CjkGlyph (&glyphs)[N]) {
    std::vector<CjkGlyphMap> m;
    const int n=cjkGlyphGrid;
    for(const auto& g : glyphs) {
        std::vector<float> bits(size_t(n)*n),smooth(size_t(n)*n);
        for(int y=0;y<n;++y)for(int x=0;x<n;++x) {
            const char h=g.rows[y*(n/4)+x/4];
            const int v=h<='9' ? h-'0' : h-'a'+10;
            bits[size_t(y)*n+x]=float((v>>(3-x%4))&1);
        }
        auto at=[&](int x,int y) {return x<0 || y<0 || x>=n || y>=n ? 0.f : bits[size_t(y)*n+x];};
        for(int y=0;y<n;++y)for(int x=0;x<n;++x) {
            float sum=0;
            for(int j=-1;j<=1;++j)for(int i=-1;i<=1;++i)sum+=at(x+i,y+j)*float((2-std::abs(i))*(2-std::abs(j)));
            smooth[size_t(y)*n+x]=sum/16;
        }
        m.push_back({g.code,float(g.advance)/n,std::move(smooth)});
    }
    return m;
}
const CjkGlyphMap* cjkGlyphMap(CjkScript script, uint32_t code) {
    static const auto japanese=cjkGlyphMaps(cjkGlyphsJapanese),chinese=cjkGlyphMaps(cjkGlyphsTraditionalChinese);
    for(const auto& g : script==CjkScript::japanese ? japanese : chinese) if(g.code==code) return &g;
    return nullptr;
}
float cjkGlyphSample(const CjkGlyphMap& g, float u, float v) {
    const int n=cjkGlyphGrid;
    u-=0.5f;v-=0.5f;
    const int x=int(std::floor(u)),y=int(std::floor(v));
    const float fx=u-x,fy=v-y;
    auto at=[&](int i,int j) {return i<0 || j<0 || i>=n || j>=n ? 0.f : g.c[size_t(j)*n+i];};
    return (at(x,y)*(1-fx)+at(x+1,y)*fx)*(1-fy)+(at(x,y+1)*(1-fx)+at(x+1,y+1)*fx)*fy;
}
// Samples per pixel side when a glyph is drawn smaller than its bitmap; texelPx is a bitmap
// texel's size in window pixels.
int cjkGlyphSamples(float texelPx) {return std::min(4,std::max(1,int(std::ceil(1/texelPx))));}
// A glyph's coverage of the pixel at (u, v) in bitmap texels, from k*k samples.
float cjkGlyphCoverage(const CjkGlyphMap& g, float u, float v, float texelPx, int k) {
    if(!(u>-2 && v>-2 && u<cjkGlyphGrid+2 && v<cjkGlyphGrid+2))return 0;
    float sum=0;
    for(int j=0;j<k;++j)for(int i=0;i<k;++i) {
        const float du=((i+0.5f)/k-0.5f)/texelPx,dv=((j+0.5f)/k-0.5f)/texelPx;
        sum+=clamp01((cjkGlyphSample(g,u+du,v+dv)-0.5f)*std::max(1.f,texelPx*1.4f)+0.5f);
    }
    return sum/(k*k);
}
uint32_t nextUtf8Code(const char*& p) {
    const auto b=static_cast<unsigned char>(*p++);
    if(b<0x80)return b;
    const int more=b>=0xf0 ? 3 : b>=0xe0 ? 2 : 1;
    uint32_t c=b&(0x3f>>more);
    for(int i=0;i<more && *p;++i)c=(c<<6)|(static_cast<unsigned char>(*p++)&0x3f);
    return c;
}
// A line of Chinese or Japanese characters only, in ems.
float cjkTextWidth(CjkScript script, const char* text) {
    float total=0;
    for(const char* p=text;*p;)
        if(const auto* g=cjkGlyphMap(script,nextUtf8Code(p)))total+=g->advance;
    return total;
}
// A line of Chinese or Japanese characters only, centred on cx, each em square from top to top+em.
void paintCjkText(Canvas& canvas, CjkScript script, const char* text, float cx, float top, float em, Rgb colour) {
    const float w=cjkTextWidth(script,text)*em,texel=em/cjkGlyphGrid,texelPx=texel*canvas.s;
    const int k=cjkGlyphSamples(texelPx);
    canvas.paint(cx-w*0.5f-1,top-1,cx+w*0.5f+1,top+em+1,[&](float x,float y) {
        float cover=0,pen=cx-w*0.5f;
        for(const char* p=text;*p;)
            if(const auto* g=cjkGlyphMap(script,nextUtf8Code(p))) {
                cover=std::max(cover,cjkGlyphCoverage(*g,(x-pen)/texel,(y-top)/texel,texelPx,k));
                pen+=g->advance*em;
            }
        return cover;
    },[&](float,float,Rgb) {return colour;});
}
// Japanese characters are an em of zaurusEm stroke font cells, on the Latin baseline.
constexpr float zaurusEm=8.f;
struct ZaurusTextItem { uint32_t code; float advance; };
std::vector<ZaurusTextItem> zaurusTextItems(const char* text, float& total) {
    std::vector<ZaurusTextItem> items;
    total=0;
    bool lastLatin=false;
    for(const char* p=text;*p;) {
        const uint32_t c=nextUtf8Code(p);
        const auto* g=c>=0x80 ? cjkGlyphMap(CjkScript::japanese,c) : nullptr;
        const float advance=c<0x80 ? tg50Glyph(char(c)).advance : g ? g->advance*zaurusEm : 0;
        items.push_back({c,advance});
        total+=advance;
        lastLatin=c<0x80;
    }
    // The stroke font's advance ends in a gap.
    if(lastLatin)total-=1.8f;
    return items;
}
float zaurusTextWidth(const char* text, float size) {
    float total;
    zaurusTextItems(text,total);
    return std::max(0.f,total)*size;
}
// Latin and Japanese on one line, centred on cx, the Latin capitals from top to top+6*size.
void paintZaurusText(Canvas& canvas, const char* text, float cx, float top, float size, Rgb colour) {
    if(!*text)return;
    float total;
    const auto items=zaurusTextItems(text,total);
    const float w=total*size,weight=std::max(0.4f,0.4f*size+0.1f);
    const float em=zaurusEm*size,emTop=top+(6-cjkGlyphAscent*zaurusEm)*size;
    const float texel=em/cjkGlyphGrid,texelPx=texel*canvas.s;
    const int k=cjkGlyphSamples(texelPx);
    canvas.paint(cx-w*0.5f-3,emTop-1,cx+w*0.5f+3,top+8*size+1,[&](float x,float y) {
        float stroke=1e9f,jp=0,pen=cx-w*0.5f;
        for(const auto& item : items) {
            if(item.code<0x80) {
                const auto& g=tg50Glyph(char(item.code));
                const float gx=(x-pen)/size+g.left,gy=(y-top)/size;
                for(const auto& s : g.segments)stroke=std::min(stroke,segment(gx,gy,s[0],s[1],s[2],s[3]));
            } else if(const auto* g=cjkGlyphMap(CjkScript::japanese,item.code)) {
                jp=std::max(jp,cjkGlyphCoverage(*g,(x-pen)/texel,(y-emTop)/texel,texelPx,k));
            }
            pen+=item.advance*size;
        }
        return std::max(canvas.edge(stroke*size-weight),jp);
    },[&](float,float,Rgb) {return colour;});
}
// The number of characters in a UTF-8 string.
size_t zaurusLength(const char* text) {
    size_t n=0;
    for(const char* p=text;*p;++p)n+=(static_cast<unsigned char>(*p)&0xc0)!=0x80;
    return n;
}
// Small blue marks printed over the number row: zoom out and in, and the backlight down and up.
float zaurusBlueMark(const char* name, float x, float y) {
    const bool zoom=name[0]=='z',more=std::strchr(name,'+')!=nullptr;
    if(zoom) {
        float d=std::min(ring(x,y,-0.8f,-0.8f,2.6f),segment(x,y,1.2f,1.2f,3.4f,3.4f));
        d=std::min(d,segment(x,y,-2.2f,-0.8f,0.6f,-0.8f));
        if(more)d=std::min(d,segment(x,y,-0.8f,-2.2f,-0.8f,0.6f));
        return d-0.55f;
    }
    // A sun with a small triangle beside it pointing up or down.
    float d=ring(x,y,1.8f,0,1.4f)-0.5f;
    for(int i=0;i<8;++i) {
        const float a=degrees(45.f*i),c=std::cos(a),s=std::sin(a);
        d=std::min(d,segment(x,y,1.8f+c*2.4f,s*2.4f,1.8f+c*3.4f,s*3.4f)-0.45f);
    }
    const float t=more ? polygon<3>(x,y,{{{-5.6f,1.6f},{-1.6f,1.6f},{-3.6f,-1.8f}}})
                       : polygon<3>(x,y,{{{-5.6f,-1.6f},{-1.6f,-1.6f},{-3.6f,1.8f}}});
    return std::min(d,t);
}

// Brightness of polished metal across a pill, t 0 to 1: a mirror of the room.
float zaurusChrome(float t) {
    static const float stops[][2]={{0,70},{0.08f,120},{0.2f,236},{0.32f,200},{0.42f,96},{0.52f,82},
                                   {0.64f,168},{0.78f,242},{0.88f,150},{1,56}};
    t=clamp01(t);
    for(size_t i=1;i<std::size(stops);++i)
        if(t<=stops[i][0]) {
            const float f=(t-stops[i-1][0])/(stops[i][0]-stops[i-1][0]);
            return stops[i-1][1]+(stops[i][1]-stops[i-1][1])*(f*f*(3-2*f));
        }
    return stops[std::size(stops)-1][1];
}

struct ZaurusColours {
    Rgb bodyTop, bodyBottom, plateTop, plateBottom;
    Rgb keyTop, keyBottom, keysInk, plateInk, plateBlue;
    // The OK key in the middle of the cursor ring; the ring, Cancel and the round app keys, and
    // the marks printed on them.
    Rgb okTop, okBottom;
    Rgb ringTop{252,252,253}, ringBottom{220,223,228}, ringInk{36,42,62};
};

// The SL-C3000 and C1000 from photos; the C3100 is the black version, the C3200 (no photo) light
// silver with dark keys.
ZaurusColours zaurusColours(DeviceType5 device) {
    const Rgb okTop{112,142,186},okBottom{64,92,140},navyTop{58,70,104},navyBottom{22,30,56};
    switch (device) {
        case deviceTypeAkita:
            return {{186, 185, 181}, {158, 157, 153}, {206, 205, 200}, {182, 181, 176},
                    {100, 103, 110}, {70, 73, 80}, {242, 244, 247}, zaurusInk, zaurusBlue, navyTop, navyBottom};
        case deviceTypeBorzoi:
            return {{49, 53, 58}, {27, 31, 35}, {61, 65, 72}, {36, 40, 46},
                    {146, 150, 158}, {108, 112, 122}, {248, 249, 251}, {224, 226, 230}, {131, 176, 232}, {44, 48, 58}, {22, 26, 34},
                    {66, 69, 76}, {34, 37, 42}, {214, 216, 222}};
        case deviceTypeZaurusC860:
        case deviceTypeTerrier:
            return {{213, 215, 219}, {182, 185, 191}, {232, 234, 237}, {204, 207, 214},
                    {78, 83, 90}, {48, 52, 59}, {242, 244, 247}, zaurusInk, zaurusBlue, okTop, okBottom};
        default:
            return {{178, 181, 187}, {150, 153, 160}, {204, 207, 212}, {180, 183, 190},
                    {252, 252, 253}, {230, 232, 236}, {34, 50, 104}, zaurusInk, zaurusBlue, okTop, okBottom};
    }
}

void paintZaurusCap(Canvas& canvas, const ZaurusKeyArt& key, bool held, const ZaurusColours& colours) {
    const SDL_Rect& b=key.bounds;
    const SDL_Rect cap{b.x+1,b.y+1,b.w-2,b.h-2};
    const float corner=std::min(cap.w,cap.h)*0.2f,sink=held ? 1.f : 0;
    auto outer=[&](float x,float y) {return deviceRoundedDistance(cap,corner,x,y);};
    // Soft shadow on the plate under the key.
    canvas.paint(cap.x-2,cap.y,cap.x+cap.w+2,cap.y+cap.h+3,[&](float x,float y) {
        return clamp01(1-outer(x,y-1.6f)/2.2f)*(held ? 0.12f : 0.28f);
    },[](float,float,Rgb) {return Rgb{90,94,104};});
    // Skirt, lighter at the top, then the outline.
    canvas.paint(cap.x-1,cap.y-1,cap.x+cap.w+1,cap.y+cap.h+1,[&](float x,float y) {return canvas.edge(outer(x,y));},
                 [&](float,float y,Rgb) {
        const Rgb c=mix(colours.keyTop*0.945f,colours.keyBottom*0.73f,clamp01((y-cap.y)/cap.h));
        return held ? c*0.82f : c;
    });
    canvas.paint(cap.x-1,cap.y-1,cap.x+cap.w+1,cap.y+cap.h+1,[&](float x,float y) {
        return canvas.edge(std::fabs(outer(x,y)+0.3f)-0.35f)*0.7f;
    },[](float,float,Rgb) {return Rgb{118,122,134};});
    // Top face, a little in from the skirt and lower down when held.
    const SDL_Rect face{cap.x+2,cap.y+1+int(sink),cap.w-4,cap.h-4};
    canvas.paint(face.x-1,face.y-1,face.x+face.w+1,face.y+face.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(face,corner*0.8f,x,y));
    },[&](float x,float y,Rgb) {
        const float t=clamp01((y-face.y)/face.h),side=std::fabs(x-face.x-face.w*0.5f)/(face.w*0.5f);
        const Rgb c=mix(colours.keyTop,colours.keyBottom,t)*(1-0.04f*side*side);
        return held ? c*0.8f : c;
    });
    // Fn wears a blue ring.
    if(std::strcmp(key.name,"fn")==0)
        canvas.paint(cap.x-2,cap.y-2,cap.x+cap.w+2,cap.y+cap.h+2,[&](float x,float y) {
            return canvas.edge(std::fabs(outer(x,y)-0.6f)-0.6f);
        },[&](float,float,Rgb) {return colours.plateBlue;});

    const Rgb ink=held ? zaurusGlow : colours.keysInk;
    const float cx=face.x+face.w*0.5f,cy=face.y+face.h*0.5f;
    auto fit=[&](const char* t,float size) {return std::min(size,(face.w-3)/std::max(1.f,zaurusTextWidth(t,1)));};
    if(*key.upper && zaurusLength(key.legend)>1) {
        // Comma and full stop: the shifted character at the top, the Japanese and Latin marks below.
        paintZaurusText(canvas,key.upper,cx,face.y+3,1.15f,ink);
        paintZaurusText(canvas,key.legend,cx,face.y+face.h-10.5f,1.3f,ink);
    } else if(*key.upper) {
        // Shifted character at the upper left, the main one lower right.
        const bool tall=face.h>24;
        paintZaurusText(canvas,key.upper,face.x+7,face.y+(tall ? 3.f : 2.5f),tall ? 1.15f : 0.95f,ink);
        paintZaurusText(canvas,key.legend,face.x+face.w-9,face.y+(tall ? 11.f : 8.f),tall ? 1.6f : 1.4f,ink);
    } else if(key.mark==ZaurusMark::enter) {
        paintZaurusText(canvas,key.legend,cx,face.y+3,fit(key.legend,1.15f),ink);
        canvas.paint(face.x,face.y,face.x+face.w,face.y+face.h,[&](float x,float y) {
            const float r=face.x+face.w-5,l=r-13,ay=face.y+face.h-6;
            float d=std::min(segment(x,y,r,ay-5,r,ay),segment(x,y,r,ay,l,ay));
            d=std::min({d,segment(x,y,l,ay,l+3.2f,ay-2.6f),segment(x,y,l,ay,l+3.2f,ay+2.6f)});
            return canvas.edge(d-0.75f);
        },[&](float,float,Rgb) {return ink;});
    } else if(key.mark==ZaurusMark::backspace) {
        paintZaurusText(canvas,key.legend,cx+5,cy-3.5f,1.15f,ink);
        canvas.paint(face.x,face.y,face.x+face.w,face.y+face.h,[&](float x,float y) {
            const float l=face.x+4,r=l+8;
            return canvas.edge(std::min(segment(x,y,l,cy,r,cy)-0.7f,
                                        polygon<3>(x,y,{{{l-1,cy},{l+3.5f,cy-3},{l+3.5f,cy+3}}})));
        },[&](float,float,Rgb) {return ink;});
    } else if(zaurusLength(key.legend)==1) {
        const float size=face.h>20 ? 2.f : 1.5f;
        paintZaurusText(canvas,key.legend,cx,cy-3*size,size,ink);
    } else if(std::strchr(key.legend,'\n')) {
        // Two short lines.
        const char* nl=std::strchr(key.legend,'\n');
        const std::string a(key.legend,nl),c(nl+1);
        const float size=std::min(fit(a.c_str(),0.95f),fit(c.c_str(),0.95f));
        paintZaurusText(canvas,a.c_str(),cx,cy-7.5f*size,size,ink);
        paintZaurusText(canvas,c.c_str(),cx,cy+1.5f*size,size,ink);
    } else if(*key.legend) {
        const float size=fit(key.legend,key.bounds.w>60 ? 1.35f : 1.15f);
        paintZaurusText(canvas,key.legend,cx,cy-3*size,size,ink);
    }
}

// Round app key with its label and glyph printed above, and the Fn layer's word below.
void paintZaurusAppKey(Canvas& canvas, const ZaurusKeyArt& key, bool held, const ZaurusColours& colours) {
    const SDL_Rect& b=key.bounds;
    const float cx=b.x+b.w*0.5f,cy=b.y+b.h*0.5f,r=b.w*0.5f;
    canvas.paint(cx-r-2,cy-r-2,cx+r+3,cy+r+4,[&](float x,float y) {
        return clamp01(1-(std::hypot(x-cx,y-cy-1.8f)-r)/2.4f)*0.3f;
    },[](float,float,Rgb) {return Rgb{90,94,104};});
    canvas.paint(cx-r-1,cy-r-1,cx+r+1,cy+r+1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-r);},
                 [&](float,float y,Rgb) {return mix(Rgb{150,154,162},Rgb{108,112,122},clamp01((y-b.y)/b.h));});
    const float face=r-3;
    canvas.paint(cx-r,cy-r,cx+r,cy+r,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy-(held ? 0.6f : 0))-face);},
                 [&](float x,float y,Rgb) {
        const float t=clamp01((y-cy+face)/(2*face)),hl=clamp01(1-std::hypot(x-cx+3,y-cy+4)/face);
        const Rgb c=mix(colours.ringTop*0.945f,colours.ringBottom*0.9f,t)+Rgb{14,14,14}*hl;
        return held ? c*0.78f : c;
    });
    // Label and glyph above; Home's are white on a black tab.
    const bool home=key.mark==ZaurusMark::home;
    const float labelTop=b.y-25,glyphY=b.y-9;
    if(home) {
        const SDL_Rect tab{int(cx-14),int(labelTop-3),28,26};
        canvas.paint(tab.x-1,tab.y-1,tab.x+tab.w+1,tab.y+tab.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(tab,2.5f,x,y));
        },[](float,float,Rgb) {return Rgb{24,26,32};});
    }
    const Rgb ink=held ? zaurusGlow : home ? Rgb{246,246,248} : colours.plateInk;
    paintZaurusText(canvas,key.legend,cx,labelTop,0.92f,ink);
    const float k=0.45f;
    canvas.paint(cx-7,glyphY-7,cx+7,glyphY+7,[&](float x,float y) {
        return canvas.edge(zaurusGlyph(key.mark,(x-cx)/k,(y-glyphY)/k)*k);
    },[&](float,float,Rgb) {return ink;});
    if(*key.blue)paintZaurusText(canvas,key.blue,cx,b.y+b.h+4,0.85f,colours.plateInk);
}

void paintZaurusKeyboard(Canvas& canvas, const ZaurusKeysHeld& held, const ZaurusColours& colours, DeviceType5 device) {
    const float W=zaurusKeyboardWidth,H=zaurusKeyboardHeight;
    const auto& art=zaurusArt();
    // Brushed silver body, a slightly lighter plate inset from its edge, and two screws. The
    // plate is set in 11 units from the sides, as on the SL-C3000, and ends 14 above the front.
    canvas.paint(-1e5f,-1e5f,1e5f,1e5f,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float t=clamp01(y/H);
        return mix(colours.bodyTop,colours.bodyBottom,t)+Rgb{3,3,3}*std::sin(y*3.1f+std::sin(x*0.05f)*2.f);
    });
    const SDL_Rect plate{11,13,int(W)-22,int(H)-27};
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(plate,12,x,y));},
                 [&](float x,float y,Rgb) {
        const float t=clamp01((y-plate.y)/plate.h);
        return mix(colours.plateTop,colours.plateBottom,t)+Rgb{3,3,3}*std::sin(y*2.7f+std::sin(x*0.04f)*2.f);
    });
    canvas.paint(0,0,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(plate,12,x,y)+0.6f)-0.5f)*0.6f;
    },[&](float,float y,Rgb) {return y<H*0.5f ? Rgb{150,154,162} : Rgb{246,247,250};});
    for(float sx : {39.f,W-37}) {
        canvas.paint(sx-4,H-50,sx+4,H-42,[&](float x,float y) {return canvas.edge(std::hypot(x-sx,y-H+46)-2.6f);},
                     [&](float x,float,Rgb) {return mix(Rgb{120,124,132},Rgb{220,222,226},clamp01((x-sx+2.6f)/5.2f));});
    }
    // The front edge rolling under, and the hinge as a slim chrome barrel along the top.
    canvas.paint(0,H-5,W,H,[&](float,float y) {return clamp01((y-H+5)/5)*0.45f;},[](float,float,Rgb) {return Rgb{60,62,68};});
    canvas.paint(0,0,W,9,[&](float x,float y) {return canvas.edge(std::max(y-8.f,std::fabs(x-W*0.5f)-W*0.5f+3));},
                 [&](float,float y,Rgb) {
        const float v=zaurusChrome(0.08f+y/8*0.84f);
        return Rgb{v,v,v*1.02f}*(colours.plateInk.r>150 ? 0.55f : 0.9f);
    });
    canvas.paint(0,8,W,12,[&](float,float y) {return clamp01(1-(y-8)/3.5f)*0.6f;},[](float,float,Rgb) {return Rgb{40,42,48};});

    // Chrome surround of the cursor ring running on round Cancel.
    const ZaurusKeyArt* ok=nullptr;const ZaurusKeyArt* cancel=nullptr;
    for(size_t i=0;i<art.count;++i) {
        if(art.keys[i].part!=ZaurusPart::keyboard)continue;
        if(art.keys[i].mark==ZaurusMark::ok)ok=&art.keys[i];
        if(art.keys[i].mark==ZaurusMark::cancel)cancel=&art.keys[i];
    }
    auto held_=[&](const ZaurusKeyArt* k) {return k && held.Held(size_t(k-art.keys));};
    if(ok && cancel) {
        const float px=ok->bounds.x+ok->bounds.w*0.5f,py=ok->bounds.y+ok->bounds.h*0.5f;
        const float qx=cancel->bounds.x+cancel->bounds.w*0.5f,qy=cancel->bounds.y+cancel->bounds.h*0.5f;
        const float R=51,rc=cancel->bounds.w*0.5f;
        auto surround=[&](float x,float y) {
            return gcSmoothMin(std::hypot(x-px,y-py)-R-4,std::hypot(x-qx,y-qy)-rc-7,9);
        };
        canvas.paint(qx-rc-12,py-R-12,px+R+12,py+R+12,[&](float x,float y) {return canvas.edge(surround(x,y));},
                     [&](float x,float y,Rgb) {
            // Polished: bright bands at the top left, dark at the bottom right.
            const float a=std::atan2(y-py,x-px);
            const float band=0.5f+0.5f*std::cos(a+2.3f);
            return mix(Rgb{92,96,106},Rgb{248,249,252},std::pow(band,0.8f))*(0.9f+0.1f*std::sin(y*0.8f));
        });
        canvas.paint(qx-rc-12,py-R-12,px+R+12,py+R+12,[&](float x,float y) {
            return canvas.edge(std::fabs(surround(x,y)+0.4f)-0.4f)*0.8f;
        },[](float,float,Rgb) {return Rgb{70,74,84};});
        // White ring, its held quarter darker, and the arrows on it.
        int quarter=-1;
        for(size_t i=0;i<art.count;++i) {
            const auto& k=art.keys[i];
            if(k.part==ZaurusPart::keyboard && k.mark>=ZaurusMark::up && k.mark<=ZaurusMark::right && held.Held(i))
                quarter=int(k.mark)-int(ZaurusMark::up);
        }
        auto inQuarter=[&](float x,float y,int q) {
            const float dx=x-px,dy=y-py;
            if(std::fabs(dx)>std::fabs(dy))return q==(dx<0 ? 2 : 3);
            return q==(dy<0 ? 0 : 1);
        };
        canvas.paint(px-R,py-R,px+R,py+R,[&](float x,float y) {return canvas.edge(std::hypot(x-px,y-py)-(R-1));},
                     [&](float x,float y,Rgb) {
            const float d=std::hypot(x-px,y-py)/R,t=clamp01((y-py+R)/(2*R));
            Rgb c=mix(colours.ringTop,colours.ringBottom,t)*(1-0.06f*d*d);
            if(quarter>=0 && inQuarter(x,y,quarter))c=c*0.8f;
            return c;
        });
        for(int q=0;q<4;++q) {
            const float dx=q==2 ? -1.f : q==3 ? 1.f : 0.f,dy=q==0 ? -1.f : q==1 ? 1.f : 0.f;
            const float ax=px+dx*37,ay=py+dy*37;
            const Rgb c=q==quarter ? zaurusGlow : colours.ringInk;
            canvas.paint(ax-6,ay-6,ax+6,ay+6,[&](float x,float y) {
                const float u=(x-ax)*dx+(y-ay)*dy,v=(x-ax)*dy-(y-ay)*dx;
                return canvas.edge(polygon<3>(u,v,{{{3.5f,0},{-2.5f,-3.8f},{-2.5f,3.8f}}}));
            },[&](float,float,Rgb) {return c;});
        }
        // Blue OK in the middle.
        const float r=18,s=held_(ok) ? 0.75f : 1.f;
        canvas.paint(px-r-2,py-r-2,px+r+2,py+r+2,[&](float x,float y) {return canvas.edge(std::hypot(x-px,y-py)-r);},
                     [&](float x,float y,Rgb) {
            const float t=clamp01((y-py+r)/(2*r)),hl=clamp01(1-std::hypot(x-px+6,y-py+8)/r);
            return (mix(colours.okTop,colours.okBottom,t)+Rgb{40,40,40}*hl)*s;
        });
        paintZaurusText(canvas,"OK",px,py-3.9f,1.3f,held_(ok) ? zaurusGlow : Rgb{248,249,252});
        // Round Cancel with its cross, and its name printed over it.
        const float cr=rc-1,cs=held_(cancel) ? 0.78f : 1.f;
        canvas.paint(qx-cr-1,qy-cr-1,qx+cr+1,qy+cr+1,[&](float x,float y) {return canvas.edge(std::hypot(x-qx,y-qy)-cr);},
                     [&](float,float y,Rgb) {
            return mix(colours.ringTop,colours.ringBottom*0.97f,clamp01((y-qy+cr)/(2*cr)))*cs;
        });
        canvas.paint(qx-6,qy-6,qx+6,qy+6,[&](float x,float y) {
            return canvas.edge(std::min(segment(x,y,qx-3.6f,qy-3.6f,qx+3.6f,qy+3.6f),
                                        segment(x,y,qx+3.6f,qy-3.6f,qx-3.6f,qy+3.6f))-1.1f);
        },[&](float,float,Rgb) {return held_(cancel) ? zaurusGlow : colours.ringInk;});
        paintZaurusText(canvas,cancel->legend,qx-4,qy-rc-17,0.88f,colours.plateInk);
    }
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=ZaurusPart::keyboard || (deviceTypeIsCorgi5(device) && zaurusArtKey(k, device)==keyInvalid))continue;
        const bool down=held.Held(i);
        if(k.mark>=ZaurusMark::up && k.mark<=ZaurusMark::cancel)continue;
        if(k.mark>=ZaurusMark::calendar && k.mark<=ZaurusMark::menu) {paintZaurusAppKey(canvas,k,down,colours);continue;}
        paintZaurusCap(canvas,k,down,colours);
        // Blue legend on the plate above the key.
        if(*k.blue) {
            const float bx=k.bounds.x+k.bounds.w*0.5f,by=k.bounds.y-7.5f;
            const bool mark=std::strncmp(k.blue,"zoom",4)==0 || std::strcmp(k.blue,"dim+")==0 ||
                            std::strcmp(k.blue,"dim-")==0;
            if(mark)
                canvas.paint(bx-7,by-4,bx+7,by+9,[&](float x,float y) {
                    return canvas.edge(zaurusBlueMark(k.blue,(x-bx)*1.15f,(y-by-2.4f)*1.15f)/1.15f);
                },[&](float,float,Rgb) {return colours.plateBlue;});
            // The 0 key's A is the smaller one (half-width letters, against full-width on 9).
            else paintZaurusText(canvas,k.blue,bx,by,std::strcmp(k.name,"0")==0 ? 0.6f : 0.8f,colours.plateBlue);
        }
    }
}

// The bezel's hard icons: grey on black. Turned, the canvas is the strip beside the clamshell
// LCD, 64 wide and 480 tall, and the icons are drawn a quarter anticlockwise.
void paintZaurusIcons(Canvas& canvas, bool turned, const ZaurusKeysHeld& held) {
    const auto& art=zaurusArt();
    const float L=zaurusIconsLength,D=zaurusIconsDepth;
    // Strip units of a canvas point.
    auto strip=[&](float x,float y) {return turned ? std::pair<float,float>{L-y,x} : std::pair<float,float>{x,y};};
    canvas.paint(-1e5f,-1e5f,1e5f,1e5f,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float across=strip(x,y).second/D;
        return mix(Rgb{30,31,35},Rgb{18,19,22},across)+Rgb{2,2,2}*speckle(x,y);
    });
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=ZaurusPart::icons)continue;
        const float cx=k.bounds.x+k.bounds.w*0.5f,cy=k.bounds.y+k.bounds.h*0.5f;
        const bool down=held.Held(i);
        const float k1=0.95f;
        canvas.paint(-1e5f,-1e5f,1e5f,1e5f,[&](float x,float y) {
            const auto [sx,sy]=strip(x,y);
            if(std::fabs(sx-cx)>16 || std::fabs(sy-cy)>16)return 0.f;
            return canvas.edge(zaurusGlyph(k.mark,(sx-cx)/k1,(sy-cy)/k1)*k1);
        },[&](float,float,Rgb) {return down ? zaurusGlow : Rgb{146,148,154};});
    }
}

// The hinge edge in view style, left of the LCD, turned a quarter so it runs down the panel: pale
// silver plastic with a thin line where it meets the LCD. Along it from the top: the OK pill, the
// ridged jog roller in its slot, the Cancel pill, then Power, their names printed beside them.
constexpr float zaurusSideMid=22;

// Text reading up the panel, the tops of its capitals at x, centred on cy.
void paintZaurusSideText(Canvas& canvas, const char* text, float x, float cy, float size, Rgb colour) {
    canvas.turned=true;
    // Turned, text units (u,v) land at panel (v,-u), so the text centre u is -cy.
    paintZaurusText(canvas,text,-cy,x,size,colour);
    canvas.turned=false;
}

void paintZaurusSide(Canvas& canvas, const ZaurusKeysHeld& held, bool dark) {
    const auto& art=zaurusArt();
    const float L=704,mid=zaurusSideMid;
    const Rgb ink = dark ? Rgb{224,226,230} : Rgb{70,72,78};
    // The plastic face, rolling off at the outer edge and the two ends, and the line by the LCD.
    canvas.paint(-1e5f,-1e5f,1e5f,1e5f,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float across=clamp01(x/zaurusSideWidth);
        Rgb c=(dark ? mix(Rgb{64,67,74},Rgb{37,41,46},across) : mix(Rgb{222,224,228},Rgb{198,201,207},across))
              +Rgb{1.5f,1.5f,1.5f}*speckle(x*3,y*3);
        if(x<3)c=mix(Rgb{150,152,158},c,clamp01(x/3)*clamp01(x/3));
        c=mix(c,Rgb{150,152,158},clamp01(x-(zaurusSideWidth-1.2f)));
        const float end=std::min(y,L-y);
        if(end<4)c=c*(0.72f+0.28f*clamp01(end/4));
        return c;
    });

    const ZaurusKeyArt* up=nullptr;const ZaurusKeyArt* down=nullptr;
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=ZaurusPart::side)continue;
        if(k.mark==ZaurusMark::jogUp) {up=&k;continue;}
        if(k.mark==ZaurusMark::jogDown) {down=&k;continue;}
        // A small silver pill in a shallow oval recess, the hit area round it larger than the pill.
        const SDL_Rect& r=k.bounds;
        const bool h=held.Held(i);
        const float cy=r.y+r.h*0.5f;
        const SDL_Rect pill{int(mid-6.5f),int(cy-13),13,26};
        const SDL_Rect well{pill.x-3,pill.y-3,pill.w+6,pill.h+6};
        canvas.paint(well.x-1,well.y-1,well.x+well.w+1,well.y+well.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(well,well.w*0.5f,x,y));
        },[&](float x,float y,Rgb p) {
            // Shaded on the side away from the light, lit along the far rim.
            const float d=-deviceRoundedDistance(well,well.w*0.5f,x,y);
            const float lit=clamp01((x-mid)/8)*clamp01(1-d/1.5f);
            return mix(p*0.86f,Rgb{238,240,244},lit*0.7f);
        });
        auto dp=[&](float x,float y) {return deviceRoundedDistance(pill,6.5f,x,y);};
        canvas.paint(pill.x-1,pill.y-1,pill.x+pill.w+1,pill.y+pill.h+1,[&](float x,float y) {return canvas.edge(dp(x,y)-0.6f);},
                     [&](float x,float y,Rgb) {
            const float d=-dp(x,y);
            if(d<0.5f)return Rgb{84,86,92};
            const float across=(x-pill.x)/pill.w;
            // Polished: a bright band, a dark middle, a lit far rim.
            float v=zaurusChrome(0.12f+across*0.8f)*0.85f+20;
            // A glint near the top end, the edge rolling off.
            const float glint=std::exp(-(std::pow(x-(pill.x+4.5f),2.f)+std::pow(y-(pill.y+6.5f),2.f))/5);
            v=v*(0.8f+0.2f*clamp01(d/2.5f))+70*glint;
            if(h)v*=0.68f;
            return Rgb{v,v,v*1.02f};
        });
        paintZaurusSideText(canvas,k.legend,mid+9.5f,cy,0.8f,h ? zaurusGlow : ink);
    }
    if(up && down) {
        // The roller sits across the edge in a dark slot and turns up and down the panel.
        const bool hu=held.Held(size_t(up-art.keys)),hd=held.Held(size_t(down-art.keys));
        const float split=float(down->bounds.y),cy=split;
        const SDL_Rect slot{int(mid-9),int(cy-32),18,64};
        canvas.paint(slot.x-2,slot.y-2,slot.x+slot.w+2,slot.y+slot.h+2,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(slot,6,x,y)-1.2f);
        },[&](float x,float,Rgb p) {return mix(p*0.8f,Rgb{240,242,246},clamp01((x-mid)/9)*0.6f);});
        canvas.paint(slot.x,slot.y,slot.x+slot.w,slot.y+slot.h,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(slot,6,x,y));},
                     [&](float x,float y,Rgb) {
            const float inside=clamp01((-deviceRoundedDistance(slot,6,x,y))/2.5f);
            Rgb c=Rgb{26,27,31}*(0.7f+0.3f*inside);
            // The roller: a cylinder seen side on, its ridges bunching towards the ends.
            const float rx=std::fabs(x-mid),ry=(y-cy)/29;
            if(rx<6.5f && std::fabs(ry)<1) {
                const float a=std::asin(ry),shade=std::cos(a);
                const float phase=(hu ? 0.5f : hd ? -0.5f : 0);
                const float ridge=0.5f+0.5f*std::cos((a*9+phase)*3.14159265f);
                float v=(46+120*shade*shade)*(0.55f+0.45f*ridge)*(0.85f+0.15f*clamp01((6.5f-rx)/2));
                if((hu && y<split) || (hd && y>=split))v*=0.62f;
                c=Rgb{v,v,v*1.04f};
            }
            return c;
        });
        // Small printed carets beyond each end of the slot.
        for(int part : {0,1}) {
            const float py=part ? slot.y+slot.h+7.f : slot.y-7.f,dir=part ? 1.f : -1.f;
            const bool h=part ? hd : hu;
            canvas.paint(mid-5,py-4,mid+5,py+4,[&](float x,float y) {
                return canvas.edge(std::min(segment(x,y,mid-3.5f,py-dir*1.8f,mid,py+dir*1.8f),
                                            segment(x,y,mid+3.5f,py-dir*1.8f,mid,py+dir*1.8f))-0.55f);
            },[&](float,float,Rgb) {return h ? zaurusGlow : Rgb{120,122,128};});
        }
    }
}

// Psion Revo family: a dark graphite body, pale blue-grey keys with dark grey legends (shifted
// above, Fn below), and a pale glass touch panel with grey line icons and a yellow System box.
// The Mako's body is a lighter charcoal; the 618c prints its icon names in Chinese. The 5mx
// family: a silver lid over a dark keyboard with near-square black keys and white legends; the
// MC218 a dark gunmetal lid with slate blue-grey keys. The Series 5: a dark grey lid and keyboard
// with charcoal keys. The
// Osaris: slate navy all over with navy keys. The Geofox One: a dark navy lid over a grey deck with
// light grey keys and dark legends. No logos or names: the badge is a plain plate.
const Rgb revoInk{58,62,68},revoGlow{226,146,44};

struct RevoBodyLook { Rgb top, bottom; };
RevoBodyLook revoBodyLook(RevoVariant variant) {
    switch(revoFamily(variant)) {
        case RevoFamily::series5: return {{70,72,76},{44,45,49}};
        case RevoFamily::osaris: return {{62,70,94},{38,44,64}};
        case RevoFamily::geofox: return {{50,51,55},{28,29,32}};
        default: break;
    }
    if(variant==RevoVariant::mako)return {{84,86,90},{54,55,59}};
    if(variant==RevoVariant::mc218)return {{54,57,64},{34,36,42}};
    if(revoFiveMx(variant))return {{186,186,192},{150,150,158}};
    return {{50,52,60},{28,29,35}};
}
RevoBodyLook revoKeyboardLook(RevoVariant variant) {
    switch(revoFamily(variant)) {
        case RevoFamily::series5: return {{60,62,66},{34,35,38}};
        case RevoFamily::osaris: return {{58,66,90},{34,40,58}};
        case RevoFamily::geofox: return {{46,47,51},{28,29,32}};
        default: break;
    }
    if(variant==RevoVariant::mc218)return {{42,44,50},{24,25,30}};
    if(revoFiveMx(variant))return {{54,58,74},{30,32,42}};
    return revoBodyLook(variant);
}
// Key caps: scale is the legend and bevel size against the Revo's keys; minor colours the shifted
// and Fn legends, fn the Fn ones instead when ownFn is set.
struct RevoKeyLook {
    float scale;
    Rgb skirtTop, skirtBottom, faceTop, faceBottom, ink, minor;
    Rgb fn{0,0,0};
    bool ownFn=false;
};
RevoKeyLook revoKeyLook(RevoVariant variant) {
    switch(revoFamily(variant)) {
        // The 5mx's near-black caps and legend sizes, the Fn legends orange.
        case RevoFamily::series7:
            return {1.35f,{70,72,80},{18,19,23},{46,48,55},{32,33,38},{236,236,238},{170,174,180},{236,146,52},true};
        case RevoFamily::series5: return {1.35f,{100,102,108},{40,41,46},{86,88,94},{70,72,77},{238,238,240},{188,190,196}};
        case RevoFamily::osaris: return {1,{84,92,118},{28,32,46},{58,66,90},{44,50,70},{240,242,246},{186,192,210}};
        case RevoFamily::geofox: return {1.2f,{132,134,138},{62,63,67},{156,158,162},{138,140,144},{16,16,18},{24,24,28}};
        default: break;
    }
    if(variant==RevoVariant::mc218)
        return {1.35f,{92,100,114},{36,40,48},{78,86,99},{63,70,82},{240,240,242},{196,202,212}};
    if(revoFiveMx(variant))
        return {1.35f,{70,72,80},{18,19,23},{46,48,55},{32,33,38},{236,236,238},{170,174,180}};
    // The Mako's caps are a neutral pale grey, the Revo's a pale slate blue.
    if(variant==RevoVariant::mako)
        return {1,{188,190,194},{126,128,132},{200,202,205},{182,184,188},revoInk,revoInk};
    return {1,{160,172,188},{100,110,126},{178,190,204},{160,172,187},{46,52,62},{46,52,62}};
}

// The stroke font's cell, with the symbols it lacks drawn the same way.
Tg50Glyph parseRevoGlyph(const char* p) {
    Tg50Glyph g{{},0,3};
    float minX=1e9f,maxX=-1e9f,px=0,py=0;bool first=true;
    while(*p) {
        char* end;
        const float x=std::strtof(p,&end);p=end+1;
        const float y=std::strtof(p,&end);p=end;
        if(!first)g.segments.push_back({px,py,x,y});
        minX=std::min(minX,x);maxX=std::max(maxX,x);
        px=x;py=y;first=false;
        if(*p=='|')first=true;
        if(*p)++p;
    }
    g.left=minX;g.advance=maxX-minX+1.8f;
    return g;
}
const Tg50Glyph* revoSymbol(const char*& c) {
    // UTF-8 symbols and accented letters on the Psion keyboard legends.
    static const Tg50Glyph pound=parseRevoGlyph("3.6,0.8 3,0 2,0 1.2,0.8 1.2,6|0,3 2.6,3|0,6 4,6");
    static const Tg50Glyph euro=parseRevoGlyph("4,0.6 3.2,0 1.8,0 1,1 1,5 1.8,6 3.2,6 4,5.4|0,2.4 2.8,2.4|0,3.6 2.8,3.6");
    static const Tg50Glyph times=parseRevoGlyph("0.6,1.6 3.4,4.4|3.4,1.6 0.6,4.4");
    static const Tg50Glyph divide=parseRevoGlyph("0,3 4,3|2,1.3 2,1.5|2,4.5 2,4.7");
    static const Tg50Glyph aUml=parseRevoGlyph("0.4,2 3,2 3.6,2.6 3.6,6 1,6 0.4,5.4 0.4,4.6 1,4 3.6,4|1.2,0.3 1.2,0.9|2.8,0.3 2.8,0.9");
    static const Tg50Glyph oUml=parseRevoGlyph("1,2 3,2 3.6,2.6 3.6,5.4 3,6 1,6 0.4,5.4 0.4,2.6 1,2|1.2,0.3 1.2,0.9|2.8,0.3 2.8,0.9");
    static const Tg50Glyph uUml=parseRevoGlyph("0.4,2 0.4,5.4 1,6 3.6,6 3.6,2|1.2,0.3 1.2,0.9|2.8,0.3 2.8,0.9");
    static const Tg50Glyph sharpS=parseRevoGlyph("0.6,6 0.6,1 1.4,0 2.8,0 3.4,0.8 3.4,1.6 2.4,2.6 3.6,3.6 3.6,5.2 2.8,6 1.8,6");
    static const Tg50Glyph degree=parseRevoGlyph("1,0.6 1.6,0 2.4,0 3,0.6 3,1.4 2.4,2 1.6,2 1,1.4 1,0.6");
    static const Tg50Glyph micro=parseRevoGlyph("0.6,2 0.6,7.4|0.6,5.4 1.2,6 3,6 3.6,5.4|3.6,2 3.6,6");
    static const Tg50Glyph section=parseRevoGlyph("3.4,0.6 2.8,0 1.2,0 0.6,0.6 0.6,1.4 3.4,3.2 3.4,4.2 2.6,4.6|1.4,1.4 0.6,1.8 0.6,2.8 3.4,4.6 3.4,5.4 2.8,6 1.2,6 0.6,5.4");
    static const Tg50Glyph invertedQuestion=parseRevoGlyph("2,0.3 2,0.6|2,2 2,3 0.5,4.2 0.5,5.2 1.2,6 2.8,6 3.6,5.2");
    static const Tg50Glyph invertedBang=parseRevoGlyph("2,0.3 2,0.6|2,2 2,6");
    static const Tg50Glyph diaeresis=parseRevoGlyph("1.2,0.4 1.2,0.8|2.8,0.4 2.8,0.8");
    static const Tg50Glyph acute=parseRevoGlyph("2.6,0 1.6,1.4");
    static const Tg50Glyph aGrave=parseRevoGlyph("0.4,2 3,2 3.6,2.6 3.6,6 1,6 0.4,5.4 0.4,4.6 1,4 3.6,4|1.4,0 2.4,1.4");
    static const Tg50Glyph aRing=parseRevoGlyph("0.4,2 3,2 3.6,2.6 3.6,6 1,6 0.4,5.4 0.4,4.6 1,4 3.6,4|1.3,0.7 2,-0.1 2.7,0.7 2,1.5 1.3,0.7");
    static const Tg50Glyph cCedilla=parseRevoGlyph("3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3,6 3.6,5.4|2,6 1.6,6.8 2.3,7.2 2,7.7 1.3,7.7");
    static const Tg50Glyph eGrave=parseRevoGlyph("0.4,4 3.6,4 3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3.4,6|1.4,0 2.4,1.4");
    static const Tg50Glyph eAcute=parseRevoGlyph("0.4,4 3.6,4 3.6,2.6 3,2 1,2 0.4,2.6 0.4,5.4 1,6 3.4,6|2.6,0 1.6,1.4");
    static const Tg50Glyph iGrave=parseRevoGlyph("2,2.3 2,6|1.4,0 2.4,1.4");
    static const Tg50Glyph eth=parseRevoGlyph("1.3,0 2.9,1.5 3.6,2.8 3.6,5.4 3,6 1,6 0.4,5.4 0.4,3.2 1,2.6 3.6,2.6|1,1.9 3,0.4");
    static const Tg50Glyph nTilde=parseRevoGlyph("0.4,6 0.4,2 3,2 3.6,2.6 3.6,6|0.7,0.9 1.4,0.3 2.6,0.9 3.3,0.3");
    static const Tg50Glyph oGrave=parseRevoGlyph("1,2 3,2 3.6,2.6 3.6,5.4 3,6 1,6 0.4,5.4 0.4,2.6 1,2|1.4,0 2.4,1.4");
    static const Tg50Glyph uGrave=parseRevoGlyph("0.4,2 0.4,5.4 1,6 3.6,6 3.6,2|1.4,0 2.4,1.4");
    static const Tg50Glyph up=parseRevoGlyph("2,6 2,0.4|0.4,2 2,0.4 3.6,2");
    static const Tg50Glyph down=parseRevoGlyph("2,0 2,5.6|0.4,4 2,5.6 3.6,4");
    static const Tg50Glyph plusMinus=parseRevoGlyph("0,2.6 4,2.6|2,0.6 2,4.6|0,6 4,6");
    static const Tg50Glyph capitalEGrave=parseRevoGlyph("4,0 0,0 0,6 4,6|0,3 3,3|1.4,-2.2 2.4,-0.8");
    const auto* u=reinterpret_cast<const unsigned char*>(c);
    if(u[0]==0xc2) {
        const Tg50Glyph* g=u[1]==0xa3 ? &pound : u[1]==0xb1 ? &plusMinus : u[1]==0xb0 ? &degree : u[1]==0xb5 ? &micro : u[1]==0xa7 ? &section : nullptr;
        if(g) {c+=2;return g;}
        switch(u[1]) {
            case 0xa1: c+=2;return &invertedBang;
            case 0xa8: c+=2;return &diaeresis;
            case 0xb4: c+=2;return &acute;
            case 0xbf: c+=2;return &invertedQuestion;
        }
    }
    if(u[0]==0xc3) {
        const Tg50Glyph* g=u[1]==0x97 ? &times : u[1]==0xb7 ? &divide : u[1]==0xa4 ? &aUml : u[1]==0xb6 ? &oUml :
                           u[1]==0xbc ? &uUml : u[1]==0x9f ? &sharpS : nullptr;
        if(g) {c+=2;return g;}
        switch(u[1]) {
            case 0x88: c+=2;return &capitalEGrave;
            case 0xa0: c+=2;return &aGrave;
            case 0xa5: c+=2;return &aRing;
            case 0xa7: c+=2;return &cCedilla;
            case 0xa8: c+=2;return &eGrave;
            case 0xa9: c+=2;return &eAcute;
            case 0xac: c+=2;return &iGrave;
            case 0xb0: c+=2;return &eth;
            case 0xb1: c+=2;return &nTilde;
            case 0xb2: c+=2;return &oGrave;
            case 0xb9: c+=2;return &uGrave;
        }
    }
    if(u[0]==0xe2 && u[1]==0x82 && u[2]==0xac) {c+=3;return &euro;}
    if(u[0]==0xe2 && u[1]==0x86 && u[2]==0x91) {c+=3;return &up;}
    if(u[0]==0xe2 && u[1]==0x86 && u[2]==0x93) {c+=3;return &down;}
    return nullptr;
}
template <class Each>
void revoGlyphs(const char* text, Each each) {
    for(const char* c=text;*c;) {
        if(const Tg50Glyph* g=revoSymbol(c)) {each(*g);continue;}
        each(tg50Glyph(*c++));
    }
}
float revoTextWidth(const char* text, float size) {
    float total=0;
    revoGlyphs(text,[&](const Tg50Glyph& g) {total+=g.advance;});
    return (total-1.8f)*size;
}
// Centred on x like tg50TextDistance, cap height from y 0 to 6*size.
float revoTextDistance(const char* text, float x, float y, float size) {
    float pen=-revoTextWidth(text,size)*0.5f,d=1e9f;
    revoGlyphs(text,[&](const Tg50Glyph& g) {
        const float gx=(x-pen)/size+g.left;
        for(const auto& s:g.segments)d=std::min(d,segment(gx,y/size,s[0],s[1],s[2],s[3]));
        pen+=g.advance*size;
    });
    return d*size;
}
void paintRevoText(Canvas& canvas, const char* text, float cx, float top, float size, Rgb colour) {
    if(!*text)return;
    const float w=revoTextWidth(text,size),weight=std::max(0.36f,0.36f*size+0.1f);
    canvas.paint(cx-w*0.5f-3,top-2*size-1,cx+w*0.5f+3,top+8*size+1,[&](float x,float y) {
        return canvas.edge(revoTextDistance(text,x-cx,y-top,size)-weight);
    },[&](float,float,Rgb) {return colour;});
}

// Contrast down or up: a half-filled circle and a minus or plus, about 9 units wide, centred.
float revoContrastMark(bool up, float x, float y) {
    const float cx=-2.2f;
    float d=std::fabs(std::hypot(x-cx,y)-1.9f)-0.4f;
    d=std::min(d,std::max(std::hypot(x-cx,y)-1.9f,x-cx));
    d=std::min(d,segment(x,y,1.6f,0,4.4f,0)-0.42f);
    if(up)d=std::min(d,segment(x,y,3,-1.4f,3,1.4f)-0.42f);
    return d;
}

// Outline triangle pointing up, down, left or right, about 9 units across, centred.
float revoArrowMark(RevoMark mark, float x, float y) {
    float u=x,v=y;
    if(mark==RevoMark::down)v=-y;
    if(mark==RevoMark::left) {u=y;v=x;}
    if(mark==RevoMark::right) {u=y;v=-x;}
    const float t=polygon<3>(u,v,{{{0,-3.6f},{4.2f,3.2f},{-4.2f,3.2f}}});
    return std::fabs(t)-0.45f;
}

// Outline block arrow pointing up, as Shift on the MC218 and the German 5mx Pro, about 10 units
// across, centred.
float revoShiftMark(float x, float y) {
    const float t=polygon<7>(x,y,{{{0,-5},{5,0},{2.4f,0},{2.4f,4.6f},{-2.4f,4.6f},{-2.4f,0},{-5,0}}});
    return std::fabs(t)-0.45f;
}
// Tab: an arrow right to a bar over an arrow left to a bar, about 12 units across, centred.
float revoTabMark(float x, float y) {
    float d=std::min(segment(x,y,-5,-2.4f,4,-2.4f),segment(x,y,5,-5,5,0.2f));
    d=std::min({d,segment(x,y,4,-2.4f,1.4f,-4.4f),segment(x,y,4,-2.4f,1.4f,-0.4f)});
    d=std::min({d,segment(x,y,5,2.4f,-4,2.4f),segment(x,y,-5,-0.2f,-5,5)});
    d=std::min({d,segment(x,y,-4,2.4f,-1.4f,0.4f),segment(x,y,-4,2.4f,-1.4f,4.4f)});
    return d-0.45f;
}

void paintRevoKey(Canvas& canvas, const RevoKeyArt& key, bool held, const RevoKeyLook& look) {
    // s scales the Revo's bevels and legends up to the 5mx's larger keys; 1 on the Revo.
    const float s=look.scale;
    const int in=int(std::lround(2*s));
    const SDL_Rect& b=key.bounds;
    const SDL_Rect cap{b.x+in,b.y+in,b.w-2*in,b.h-2*in};
    const bool enter=key.lower.w>0;
    // The lower half reaches well up into the upper one so the two faces join.
    const SDL_Rect low{key.lower.x+in,key.lower.y-int(std::lround(10*s)),key.lower.w-2*in,key.lower.h+int(std::lround(8*s))};
    auto outer=[&](float x,float y) {
        const float d=deviceRoundedDistance(cap,3.5f*s,x,y);
        return enter ? gcSmoothMin(d,deviceRoundedDistance(low,3.5f*s,x,y),0.8f*s) : d;
    };
    const float sink=held ? s : 0;
    const float bottom=float(enter ? low.y+low.h : cap.y+cap.h);
    // Shadow in the well, then the skirt and the top face inset from it.
    canvas.paint(cap.x-2*s,cap.y,cap.x+cap.w+2*s,bottom+3*s,[&](float x,float y) {
        return clamp01(1-outer(x,y-1.5f*s)/(2.f*s))*(held ? 0.15f : 0.4f);
    },[](float,float,Rgb) {return Rgb{8,9,12};});
    canvas.paint(cap.x-1,cap.y-1,cap.x+cap.w+1,bottom+1,[&](float x,float y) {return canvas.edge(outer(x,y));},
                 [&](float,float y,Rgb) {
        const Rgb c=mix(look.skirtTop,look.skirtBottom,clamp01((y-cap.y)/(bottom-cap.y)));
        return held ? c*0.8f : c;
    });
    auto face=[&](float x,float y) {return outer(x,y-0.6f*s-sink*0.6f)+2.2f*s;};
    canvas.paint(cap.x,cap.y,cap.x+cap.w,bottom,[&](float x,float y) {return canvas.edge(face(x,y));},
                 [&](float x,float y,Rgb) {
        const float t=clamp01((y-cap.y)/(bottom-cap.y)),side=std::fabs(x-cap.x-cap.w*0.5f)/(cap.w*0.5f);
        const Rgb c=mix(look.faceTop,look.faceBottom,t)*(1-0.03f*side*side)+Rgb{2,2,2}*speckle(x,y);
        return held ? c*0.78f : c;
    });

    const Rgb ink=held ? revoGlow : look.ink,minor=held ? revoGlow : look.minor;
    const Rgb fnInk=held ? revoGlow : look.ownFn ? look.fn : look.minor;
    // Taller caps than the legends need (the 5mx's) spread them from the middle.
    const float slack=std::max(0.f,(cap.h-30*s)*0.5f);
    const float cx=cap.x+cap.w*0.5f,top=cap.y+1.5f*s+sink+slack;
    auto fit=[&](const char* t,float size) {return std::min(size*s,(cap.w-6*s)/std::max(1.f,revoTextWidth(t,1)));};
    auto shape=[&](float sx,float sy,float scale,Rgb colour,auto distance) {
        canvas.paint(sx-7*s,sy-6*s,sx+7*s,sy+6*s,[&](float x,float y) {
            return canvas.edge(distance((x-sx)/scale,(y-sy)/scale)*scale);
        },[&](float,float,Rgb) {return colour;});
    };
    // Fn legend under the main one: a word, a symbol or a contrast mark.
    auto fnLegend=[&](float y) {
        if(!*key.fn)return;
        if(std::strncmp(key.fn,"contrast",8)==0) {
            const bool up=key.fn[8]=='+';
            shape(cx,y+2.4f*s,0.85f*s,fnInk,[&](float x,float yy) {return revoContrastMark(up,x,yy);});
        } else if(const char* nl=std::strchr(key.fn,'\n')) {
            const std::string a(key.fn,nl),c(nl+1);
            paintRevoText(canvas,a.c_str(),cx,y-2.2f*s,0.62f*s,fnInk);
            paintRevoText(canvas,c.c_str(),cx,y+3.6f*s,0.62f*s,fnInk);
        } else {
            // A word is fitted to the cap. The Revo's art counts its UTF-8 symbols as words too.
            int glyphs=0;
            revoGlyphs(key.fn,[&](const Tg50Glyph&) {++glyphs;});
            const bool word=s==1 ? std::strlen(key.fn)>1 : glyphs>1;
            paintRevoText(canvas,key.fn,cx,y,word ? fit(key.fn,0.66f) : 0.8f*s,fnInk);
        }
    };
    const float fnY=cap.y+cap.h-8.5f*s+sink-slack;
    switch(key.mark) {
        case RevoMark::up: case RevoMark::down: case RevoMark::left: case RevoMark::right:
            shape(cx,top+7*s,s,ink,[&](float x,float y) {return revoArrowMark(key.mark,x,y);});
            fnLegend(fnY);
            return;
        case RevoMark::shift:
            shape(cx,top+7*s,1.1f*s,ink,[&](float x,float y) {return revoShiftMark(x,y);});
            fnLegend(fnY);
            return;
        case RevoMark::tab:
            shape(cx,top+7*s,s,ink,[&](float x,float y) {return revoTabMark(x,y);});
            fnLegend(fnY);
            return;
        case RevoMark::enter: {
            if(!enter) {
                // A one-row Enter: a return arrow alone, down and left.
                const float ax=cx+6*s,ay=cap.y+cap.h*0.5f+3*s+sink;
                canvas.paint(cap.x,cap.y,cap.x+cap.w,cap.y+cap.h,[&](float x,float y) {
                    float d=std::min(segment(x,y,ax,ay-8*s,ax,ay),segment(x,y,ax,ay,ax-12*s,ay));
                    d=std::min({d,segment(x,y,ax-12*s,ay,ax-9*s,ay-2.4f*s),segment(x,y,ax-12*s,ay,ax-9*s,ay+2.4f*s)});
                    return canvas.edge(d-0.55f*s);
                },[&](float,float,Rgb) {return ink;});
                return;
            }
            paintRevoText(canvas,key.legend,cx,top+1*s,fit(key.legend,0.78f),ink);
            // The return arrow runs down into the lower half and points left.
            const float ax=low.x+low.w-7.f*s,ay=low.y+low.h-8.f*s+sink;
            canvas.paint(low.x,cap.y+cap.h-10*s,low.x+low.w,low.y+low.h,[&](float x,float y) {
                float d=std::min(segment(x,y,ax,cap.y+cap.h-6.f*s,ax,ay),segment(x,y,ax,ay,ax-12*s,ay));
                d=std::min({d,segment(x,y,ax-12*s,ay,ax-9*s,ay-2.4f*s),segment(x,y,ax-12*s,ay,ax-9*s,ay+2.4f*s)});
                return canvas.edge(d-0.5f*s);
            },[&](float,float,Rgb) {return ink;});
            return;
        }
        case RevoMark::del:
            paintRevoText(canvas,key.legend,cx,top+1*s,fit(key.legend,0.78f),ink);
            canvas.paint(cx-9*s,fnY-3*s,cx+9*s,fnY+6*s,[&](float x,float y) {
                const float ay=fnY+2*s;
                return canvas.edge(std::min({segment(x,y,cx-7*s,ay,cx+7*s,ay),segment(x,y,cx-7*s,ay,cx-4*s,ay-2.2f*s),
                                             segment(x,y,cx-7*s,ay,cx-4*s,ay+2.2f*s)})-0.5f*s);
            },[&](float,float,Rgb) {return ink;});
            return;
        case RevoMark::fn:
            paintRevoText(canvas,key.legend,cx,top+1*s,0.78f*s,ink);
            // An outline triangle pointing down over a bar.
            canvas.paint(cx-10*s,fnY-6*s,cx+10*s,fnY+7*s,[&](float x,float y) {
                const float u=(x-cx)/s,v=(y-fnY)/s;
                const float t=std::fabs(polygon<3>(u,v,{{{-6,-3.5f},{6,-3.5f},{0,1.8f}}}))-0.45f;
                return canvas.edge(std::min(t,std::fabs(box(u,v,-7,3.2f,7,5.2f))-0.4f)*s);
            },[&](float,float,Rgb) {return ink;});
            return;
        default: break;
    }
    const bool single=revoTextWidth(key.legend,1)<5;
    if(*key.upper) {
        // Number row and punctuation: shifted above, main in the middle, Fn below.
        paintRevoText(canvas,key.upper,cx,top,0.8f*s,minor);
        paintRevoText(canvas,key.legend,cx,top+8.5f*s,0.9f*s,ink);
        fnLegend(fnY+1*s);
    } else if(single && *key.legend) {
        // A letter, large and a little high, its Fn symbol under it.
        paintRevoText(canvas,key.legend,cx,top+(*key.fn ? 1.5f : 4.5f)*s,1.45f*s,ink);
        fnLegend(fnY+1*s);
    } else if(*key.legend) {
        paintRevoText(canvas,key.legend,cx,top+1*s,fit(key.legend,0.78f),ink);
        fnLegend(fnY);
    } else {
        // Space: only its Fn word, low on the bar.
        fnLegend(fnY);
    }
}

void paintRevoBody(Canvas& canvas, const RevoBodyLook& look, float W, float H, float topRound, float bottomRound) {
    const SDL_Rect r{0,0,int(W),int(H)};
    canvas.paint(0,0,W,H,[&](float x,float y) {
        const float corner=y<H*0.5f ? topRound : bottomRound;
        return canvas.edge(deviceRoundedDistance(r,corner,x,y));
    },[&](float x,float y,Rgb) {
        const float t=clamp01(y/H),side=std::fabs(x-W*0.5f)/(W*0.5f);
        return mix(look.top,look.bottom,t)*(1-0.12f*side*side)+Rgb{3,3,3}*speckle(x*0.6f,y*0.6f);
    });
}

void paintRevoKeyboard(Canvas& canvas, RevoVariant variant, const RevoArt& art, const RevoKeysHeld& held, uint8_t light) {
    const auto& g=revoGeometry(variant);
    const float W=g.bodyWidth,H=g.keyboardHeight;
    paintRevoBody(canvas,revoKeyboardLook(variant),W,H,2,14);
    // The lid's hinge shadow along the top, and a dark well round the keys.
    canvas.paint(0,0,W,6,[&](float,float y) {return clamp01(1-y/5.f)*0.75f;},[](float,float,Rgb) {return Rgb{8,8,10};});
    const SDL_Rect well{8,7,int(W)-16,int(H)-15};
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(well,6,x,y));},
                 [&](float,float y,Rgb) {return mix(Rgb{20,21,25},Rgb{30,31,36},clamp01(y/H));});
    canvas.paint(0,0,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(well,6,x,y)-0.8f)-0.5f)*clamp01((y-H*0.3f)/H)*0.6f;
    },[](float,float,Rgb) {return Rgb{110,114,124};});
    // Red for Revo charging or 5mx recording, green for 5mx external power.
    const RevoKeyLook look=revoKeyLook(variant);
    auto keys=[&] {
        for(size_t i=0;i<art.count;++i)
            if(art.keys[i].part==RevoPart::keyboard) {
                RevoKeyArt key=art.keys[i];
                // The Revo's rows are as far apart as the caps are high: the painted cap is
                // shorter, the hit rect stays the art's.
                if(revoFamily(variant)==RevoFamily::revo && key.bounds.h>=40) {++key.bounds.y;key.bounds.h-=3;}
                paintRevoKey(canvas,key,held.Held(i),look);
            }
    };
    if(g.chargeLight.w<=0) {keys();return;}
    const bool green = light == AttentionState::green;
    const auto& l=g.chargeLight;
    const float lx=l.x+l.w*0.5f,ly=l.y+l.h*0.5f;
    canvas.paint(l.x-1,l.y-1,l.x+l.w+1,l.y+l.h+1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(l,2.5f,x,y));},
                 [](float,float,Rgb) {return Rgb{60,62,68};});
    const SDL_Rect lens{l.x+2,l.y+2,l.w-4,l.h-4};
    canvas.paint(lens.x-1,lens.y-1,lens.x+lens.w+1,lens.y+lens.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(lens,1.5f,x,y));
    },[&](float x,float y,Rgb) {
        if(!light)return mix(Rgb{34,20,22},Rgb{14,10,12},clamp01((y-lens.y)/lens.h));
        const float hot=clamp01(1-std::hypot((x-lx)*1.6f,(y-ly)*0.6f)/6.f);
        if(green)return mix(Rgb{26,155,55},Rgb{175,255,180},hot*hot);
        return mix(Rgb{200,24,20},Rgb{255,170,150},hot*hot);
    });
    if(light)
        canvas.paint(l.x-8,l.y-8,l.x+l.w+8,l.y+l.h+8,[&](float x,float y) {
            return clamp01(1-(deviceRoundedDistance(l,2.5f,x,y))/7.f)*0.35f*(deviceRoundedDistance(l,2.5f,x,y)>0);
        },[&](float,float,Rgb) {return green ? Rgb{40,200,65} : Rgb{230,40,30};});
    keys();
}

// Line icons of the icon bar, about 24 units across, centred.
float revoIcon(RevoMark mark, float x, float y) {
    const float line=0.85f;
    auto rect=[&](float x0,float y0,float x1,float y1) {return std::fabs(box(x,y,x0,y0,x1,y1))-line;};
    switch(mark) {
        case RevoMark::menu: {
            // A dropped-down menu with three items, the top one picked.
            float d=std::min(rect(-9,-6,7,9),box(x,y,-9,-9,7,-5.5f));
            for(float r:{-2.f,1.6f,5.2f})d=std::min(d,segment(x,y,-6,r,4,r)-0.6f);
            return std::min(d,polygon<3>(x,y,{{{3,-2.6f},{10,2},{6.4f,2.4f}}}));
        }
        case RevoMark::clipboard: {
            float d=std::min(rect(-8,-7,6,10),box(x,y,-4,-9.5f,2,-5.5f));
            // Scissors over its lower right corner.
            d=std::min({d,ring(x,y,4,8,2)-line*0.7f,ring(x,y,9,6,2)-line*0.7f});
            return std::min({d,segment(x,y,5.4f,6.6f,10,-1)-line*0.8f,segment(x,y,7.6f,5,2,-1)-line*0.8f});
        }
        case RevoMark::infrared: {
            // A small clamshell beaming from its end.
            float d=std::min(rect(-10,2,3,8),segment(x,y,-10,2,-6,-5)-line);
            d=std::min(d,segment(x,y,-6,-5,3,2)-line);
            for(float r:{4.f,7.f,10.f})d=std::min(d,arc(x,y,3,2,r,degrees(-80),degrees(-10))-line*0.8f);
            return d;
        }
        case RevoMark::zoomIn: case RevoMark::zoomOut: {
            float d=std::min(ring(x,y,2,-2,6.5f)-line,segment(x,y,-2.6f,2.6f,-9,9)-1.6f);
            d=std::min(d,segment(x,y,-1.4f,-2,5.4f,-2)-line);
            if(mark==RevoMark::zoomIn)d=std::min(d,segment(x,y,2,-5.4f,2,1.4f)-line);
            return d;
        }
        case RevoMark::system: {
            // A swirl with three strokes flying off it.
            float d=arc(x,y,-1,3,6,degrees(-200),degrees(80))-line;
            d=std::min(d,arc(x,y,0,3,2.6f,degrees(-180),degrees(140))-line);
            for(int i=0;i<3;++i)d=std::min(d,segment(x,y,2.f+i*3.f,-4.f-i*0.6f,4.f+i*3.4f,-9.f+i*0.4f)-line*0.8f);
            return d;
        }
        case RevoMark::contacts: {
            // A card file: a box with cards standing in it.
            float d=std::min(rect(-10,1,10,9),segment(x,y,-4,1,-4,-8)-line);
            d=std::min({d,segment(x,y,-4,-8,6,-8)-line,segment(x,y,6,-8,6,1)-line,segment(x,y,-7,1,-7,-5)-line,
                        segment(x,y,-7,-5,-4,-5)-line});
            return std::min(d,segment(x,y,-1,-4,3,-4)-0.6f);
        }
        case RevoMark::agenda: {
            const float l=polygon<4>(x,y,{{{-0.6f,-5},{-10,-7.5f},{-10,6},{-0.6f,8.5f}}});
            const float r=polygon<4>(x,y,{{{0.6f,-5},{10,-7.5f},{10,6},{0.6f,8.5f}}});
            float d=std::min(std::fabs(l),std::fabs(r))-line;
            for(float k:{-2.f,1.f,4.f})d=std::min({d,segment(x,y,-8,k-1.5f,-3,k-0.5f)-0.5f,segment(x,y,3,k-0.5f,8,k-1.5f)-0.5f});
            return d;
        }
        case RevoMark::email: {
            float d=std::min(rect(-10,-3,6,8),segment(x,y,-10,-3,-2,3)-line);
            d=std::min(d,segment(x,y,6,-3,-2,3)-line);
            // A small globe behind the envelope's corner.
            const float g=std::fabs(std::hypot(x-6,y+5)-4.5f)-line*0.8f;
            return std::min(d,std::max(g,-box(x,y,-10.5f,-3.5f,6.5f,8.5f)));
        }
        case RevoMark::phone: {
            float d=std::min(std::fabs(deviceRoundedDistance(SDL_Rect{-4,-6,9,17},2,x,y))-line,segment(x,y,3,-6,3,-10)-line);
            d=std::min(d,std::fabs(box(x,y,-2,-4,3,0))-0.5f);
            for(int i=0;i<3;++i)for(int j=0;j<3;++j)d=std::min(d,std::hypot(x+1.f-j*2.f,y-2.5f-i*2.5f)-0.7f);
            return d;
        }
        case RevoMark::time: {
            // A globe with clock hands.
            float d=std::fabs(std::hypot(x,y)-9)-line;
            d=std::min(d,std::fabs(std::hypot(x/4.f,y/9.f)-1)*4.f-line*0.7f);
            d=std::min(d,segment(x,y,-9,0,9,0)-line*0.7f);
            return std::min({d,segment(x,y,0,0,5,-5)-1.1f,segment(x,y,0,0,0,-7)-1.1f});
        }
        case RevoMark::calc: {
            float d=std::min(rect(-7,-9,7,9),std::fabs(box(x,y,-4.5f,-6.5f,4.5f,-2.5f))-0.5f);
            for(int i=0;i<3;++i)for(int j=0;j<3;++j)d=std::min(d,box(x,y,-4.6f+j*3.6f,0.f+i*2.8f,-2.6f+j*3.6f,1.6f+i*2.8f));
            return d;
        }
        case RevoMark::jotter: {
            float d=rect(-9,-8,4,9);
            for(float k:{-4.f,-0.5f,3.f})d=std::min(d,segment(x,y,-6.5f,k,1.5f,k)-0.5f);
            // A pencil laid across it.
            d=std::min(d,segment(x,y,-1,6,9,-6)-1.4f);
            return std::min(d,std::fabs(segment(x,y,-1,6,9,-6)-1.4f)-0.4f);
        }
        case RevoMark::extras: {
            float d=1e9f;
            for(int i=0;i<3;++i) {
                const float o=i*3.f;
                d=std::min({d,rect(-9+o,-4+o*0.6f,5+o,6+o*0.6f),box(x,y,-9+o,-6+o*0.6f,-4+o,-4+o*0.6f)});
            }
            return d;
        }
        case RevoMark::word: {
            // A page with a turned corner and lines of text.
            float d=std::fabs(polygon<5>(x,y,{{{-7,-9},{3,-9},{7,-5},{7,9},{-7,9}}}))-line;
            d=std::min({d,segment(x,y,3,-9,3,-5)-0.6f,segment(x,y,3,-5,7,-5)-0.6f});
            for(float k:{-4.5f,-1.f,2.5f,6.f})d=std::min(d,segment(x,y,-4,k,k<-2 ? 0.f : 4.f,k)-0.5f);
            return d;
        }
        case RevoMark::sheet: {
            // A grid with a shaded heading row.
            float d=std::min(rect(-10,-8,10,8),box(x,y,-10,-8,10,-4.5f));
            for(float k:{-3.5f,3.f})d=std::min(d,segment(x,y,k,-8,k,8)-0.5f);
            for(float k:{-0.5f,3.8f})d=std::min(d,segment(x,y,-10,k,10,k)-0.5f);
            return d;
        }
        case RevoMark::desktop: {
            // A screen on a stand.
            float d=std::min(rect(-9,-8,9,4),std::fabs(box(x,y,-6.5f,-5.5f,6.5f,1.5f))-0.4f);
            return std::min({d,segment(x,y,0,4,0,7.5f)-line,segment(x,y,-5,8.5f,5,8.5f)-line});
        }
        case RevoMark::calendar: {
            // A page with two rings and a grid of days.
            float d=std::min(rect(-9,-6,9,9),segment(x,y,-9,-2,9,-2)-0.6f);
            d=std::min({d,segment(x,y,-5,-9,-5,-4)-line,segment(x,y,5,-9,5,-4)-line});
            for(int i=0;i<2;++i)for(int j=0;j<4;++j)d=std::min(d,std::hypot(x+5.4f-j*3.6f,y-1.6f-i*3.6f)-0.8f);
            return d;
        }
        case RevoMark::message: {
            float d=std::min(rect(-10,-6,10,7),segment(x,y,-10,-6,0,1.5f)-line);
            return std::min(d,segment(x,y,10,-6,0,1.5f)-line);
        }
        case RevoMark::internet: {
            // A globe: rim, a meridian and three lines of latitude.
            float d=std::fabs(std::hypot(x,y)-9)-line;
            d=std::min(d,std::fabs(std::hypot(x/4.f,y/9.f)-1)*4.f-line*0.7f);
            d=std::min(d,segment(x,y,-9,0,9,0)-line*0.7f);
            for(float k:{-5.f,5.f}) {
                const float half=std::sqrt(81-k*k);
                d=std::min(d,segment(x,y,-half,k,half,k)-line*0.6f);
            }
            return d;
        }
        case RevoMark::data: {
            // A card box with an open drawer and cards standing in it.
            float d=std::min(rect(-10,-2,8,9),rect(-6,-9,10,-2));
            d=std::min({d,segment(x,y,-6,3,4,3)-0.6f,segment(x,y,-2,-6,6,-6)-0.6f});
            return std::min(d,segment(x,y,-1,5.5f,-1,7)-1);
        }
        case RevoMark::sketch: {
            // A frame with a wavy line and a pencil.
            float d=rect(-10,-8,8,8);
            d=std::min(d,arc(x,y,-4,4,4,degrees(180),degrees(360))-0.6f);
            d=std::min(d,arc(x,y,4,4,4,degrees(0),degrees(180))-0.6f);
            return std::min(d,segment(x,y,0,0,10,-10)-1.3f);
        }
        case RevoMark::filer: {
            // A folder with its tab.
            float d=rect(-10,-4,10,8);
            d=std::min({d,segment(x,y,-10,-4,-10,-7)-line,segment(x,y,-10,-7,-3,-7)-line,segment(x,y,-3,-7,-1,-4)-line});
            return d;
        }
        case RevoMark::backlight: {
            // A bulb with rays.
            float d=std::fabs(std::hypot(x,y+1)-4.5f)-line;
            d=std::min(d,segment(x,y,-2,5,2,5)-line);
            for(int i=0;i<5;++i) {
                const float a=degrees(-180+i*45.f);
                d=std::min(d,segment(x,y,std::cos(a)*7,std::sin(a)*7-1,std::cos(a)*9.5f,std::sin(a)*9.5f-1)-line*0.8f);
            }
            return d;
        }
        case RevoMark::power: {
            // A ring broken at the top with a bar through the gap.
            const float d=std::max(std::fabs(std::hypot(x,y)-6)-line*1.2f,-box(x,y,-3.2f,-10,3.2f,-1));
            return std::min(d,segment(x,y,0,-8,0,-1)-line*1.2f);
        }
        case RevoMark::app:
            // A card with a ring at its upper left for the number painted in it.
            return std::min(std::max(rect(-4,-5,9,9),-(std::hypot(x+5,y+6)-5.2f)),std::fabs(std::hypot(x+5,y+6)-4.6f)-line*0.8f);
        case RevoMark::contrast: {
            // A circle, its left half filled.
            const float r=std::hypot(x,y);
            return std::min(std::fabs(r-7)-line,std::max(r-7,x));
        }
        case RevoMark::keyboard: {
            // A keyboard: an outline with two rows of keys and a space bar.
            float d=rect(-11,-6,11,7);
            for(float kx=-7.5f;kx<=7.6f;kx+=3.75f)d=std::min({d,box(x,y,kx-1,-3.4f,kx+1,-1.6f),box(x,y,kx-1,0,kx+1,1.8f)});
            return std::min(d,box(x,y,-5,3.4f,5,4.8f));
        }
        default: return 1e9f;
    }
}

void paintRevoLid(Canvas& canvas, RevoVariant variant, const RevoArt& art, const RevoKeysHeld& held, bool keyboardBelow) {
    const float W=revoBodyWidth,H=revoLidHeight;
    const RevoBodyLook look=revoBodyLook(variant);
    paintRevoBody(canvas,look,W,H,14,keyboardBelow ? 2.f : 14.f);
    const float px=revoPanelX,py=revoPanelY,pw=revoDigitiserWidth,ph=revoDigitiserHeight;
    // The glass: the touch panel, the strip of printed names under it, and a dark rim round both.
    const SDL_Rect glass{int(px)-3,int(py)-3,int(pw)+6,int(ph)+16+6};
    canvas.paint(glass.x-2,glass.y-2,glass.x+glass.w+2,glass.y+glass.h+2,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(glass,3,x,y));
    },[](float,float,Rgb) {return Rgb{14,15,18};});
    canvas.paint(px,py,px+pw,py+ph,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return mix(Rgb{214,220,212},Rgb{198,206,198},clamp01((y-py)/ph))+Rgb{2,2,2}*speckle(x,y);
    });
    canvas.paint(px,py+ph,px+pw,py+ph+16,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{194,198,204};});
    // LCD area, covered by the guest picture when running.
    const float lx=px+revoLcdX,ly=py+revoLcdY;
    canvas.paint(lx-1,ly-1,lx+481,ly+161,[&](float x,float y) {return canvas.edge(std::fabs(box(x,y,lx-0.6f,ly-0.6f,lx+480.6f,ly+160.6f))-0.5f);},
                 [](float,float,Rgb) {return Rgb{150,156,148};});
    canvas.paint(lx,ly,lx+480,ly+160,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{178,186,170};});
    // Icons: the System box is yellow; a held icon goes dark with an amber glyph.
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=RevoPart::silkscreen)continue;
        const bool down=held.Held(i);
        const float x0=px+k.bounds.x,y0=py+k.bounds.y,x1=x0+k.bounds.w,y1=y0+k.bounds.h;
        if(k.mark==RevoMark::system || down)
            canvas.paint(x0,y0,x1,y1,[](float,float) {return 1.f;},[&](float,float,Rgb) {
                return down ? Rgb{96,100,96} : Rgb{226,220,128};
            });
        const float cx=(x0+x1)*0.5f,cy=(y0+y1)*0.5f;
        const float s=k.bounds.w>50 ? 1.15f : std::min(1.f,(k.bounds.h-1)/27.f);
        canvas.paint(cx-14*s,cy-13*s,cx+14*s,cy+13*s,[&](float x,float y) {
            return canvas.edge(revoIcon(k.mark,(x-cx)/s,(y-cy)/s)*s);
        },[&](float,float,Rgb) {return down ? revoGlow : Rgb{72,78,76};});
        if(k.bounds.y>=revoLcdY+160) {
            // The 618c's Chinese names are an em of 10 units from 3 units down the strip.
            const bool chinese=variant==RevoVariant::psion618c;
            const float ty=chinese ? py+ph+3 : py+ph+4.5f;
            const bool extras=k.mark==RevoMark::extras;
            const char* name=revoIconName(variant,k);
            const float tw=chinese ? cjkTextWidth(CjkScript::traditionalChinese,name)*10 : revoTextWidth(name,0.95f);
            const float tx=extras ? cx-4 : cx;
            if(chinese)paintCjkText(canvas,CjkScript::traditionalChinese,name,tx,ty,10,down ? Rgb{150,80,10} : Rgb{40,44,52});
            else paintRevoText(canvas,name,tx,ty,0.95f,down ? Rgb{150,80,10} : Rgb{40,44,52});
            // The triangle after Extras sits at the middle of the name.
            const float dy=chinese ? 2.f : 0.f;
            if(extras)
                canvas.paint(tx+tw*0.5f+1,ty-1+dy,tx+tw*0.5f+10,ty+7+dy,[&](float x,float y) {
                    const float ax=tx+tw*0.5f+5.5f,ay=ty+3+dy;
                    return canvas.edge(std::fabs(polygon<3>(x-ax,y-ay,{{{0,-3},{3.4f,2.8f},{-3.4f,2.8f}}}))-0.4f);
                },[&](float,float,Rgb) {return down ? Rgb{150,80,10} : Rgb{40,44,52};});
        }
    }
    // Thin printed lines between the LCD and the icon bar.
    canvas.paint(px,py,px+pw,py+ph,[&](float x,float y) {
        const float v=std::fabs(x-lx+2.5f),h=std::fabs(y-(py+revoLcdY+162.5f));
        const float d=std::min(y<=py+revoLcdY+162.5f ? v : 1e9f,h);
        return canvas.edge(d-0.35f)*0.7f;
    },[](float,float,Rgb) {return Rgb{120,128,124};});
    // A plain badge plate centred over the glass; the Mako's is wider. The Revo Plus and the
    // Mako have their 16 MB printed at the upper left.
    const float bw=variant==RevoVariant::mako ? 54.f : 34.f,bx=W*0.5f-bw*0.5f;
    const SDL_Rect badge{int(bx),2,int(bw),7};
    canvas.paint(badge.x-1,badge.y-1,badge.x+badge.w+1,badge.y+badge.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(badge,1.5f,x,y));
    },[](float,float y,Rgb) {return mix(Rgb{236,238,240},Rgb{186,190,196},clamp01((y-2)/7));});
    if(variant==RevoVariant::revoPlus || variant==RevoVariant::mako)
        paintRevoText(canvas,"16MB",36,3.5f,0.75f,Rgb{170,174,182});
    // The hinge along the bottom when the keyboard is below.
    if(keyboardBelow)
        canvas.paint(0,H-5,W,H,[&](float,float y) {return clamp01((y-(H-5))/4.f)*0.6f;},[](float,float,Rgb) {return Rgb{10,10,12};});
}

// The 5mx family's lid: the bezel round a 695x280 touch panel whose left strip and bottom bar are
// pale printed glass with the icons and their names on it, a strip along the top bezel with a plain
// badge plate (and on the 5mx the memory size) on it, and the three recorder buttons in a row right
// of the strip. The MC218's gunmetal lid has a silver strip. The Series 5's dark grey lid has a
// near-black strip, the bar's names printed in white on the bezel under the panel, no memory size
// and a dark badge plate.
void paintFiveMxLid(Canvas& canvas, RevoVariant variant, const RevoArt& art, const RevoKeysHeld& held, bool keyboardBelow) {
    const auto& g=revoGeometryFiveMx;
    const float W=g.bodyWidth,H=g.lidHeight;
    const bool mc218=variant==RevoVariant::mc218;
    const bool s5=revoFamily(variant)==RevoFamily::series5;
    paintRevoBody(canvas,revoBodyLook(variant),W,H,14,keyboardBelow ? 2.f : 14.f);
    const float px=g.panelX,py=g.panelY,pw=g.digitiserWidth,ph=g.digitiserHeight;
    // The strip along the top bezel, stopping short of the recorder buttons: silver on the dark
    // MC218 lid, near black on the Series 5, a darker grey on the silver 5mx ones.
    {
        const SDL_Rect strip{int(px),4,610-int(px),18};
        const Rgb top=mc218 ? Rgb{204,206,212} : s5 ? Rgb{40,41,45} : Rgb{148,150,158};
        const Rgb bottom=mc218 ? Rgb{164,166,172} : s5 ? Rgb{24,25,28} : Rgb{120,122,130};
        canvas.paint(strip.x-1,strip.y-1,strip.x+strip.w+1,strip.y+strip.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(strip,2,x,y));
        },[&](float x,float y,Rgb) {
            return mix(top,bottom,clamp01((y-strip.y)/strip.h))+Rgb{3,3,3}*speckle(x,y);
        });
    }
    // The glass: a dark rim round the touch panel.
    const SDL_Rect glass{int(px)-3,int(py)-3,int(pw)+6,int(ph)+6};
    canvas.paint(glass.x-2,glass.y-2,glass.x+glass.w+2,glass.y+glass.h+2,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(glass,3,x,y));
    },[](float,float,Rgb) {return Rgb{30,31,35};});
    const float lx=px+g.lcdX,ly=py+g.lcdY,lw=g.lcdWidth,lh=g.lcdHeight;
    // The printed strip and bar, pale grey-white.
    canvas.paint(px,py,px+pw,py+ph,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return mix(Rgb{230,232,228},Rgb{214,216,212},clamp01((y-py)/ph))+Rgb{2,2,2}*speckle(x,y);
    });
    // LCD area, covered by the guest picture when running.
    canvas.paint(lx-1,ly-1,lx+lw+1,ly+lh+1,[&](float x,float y) {return canvas.edge(std::fabs(box(x,y,lx-0.6f,ly-0.6f,lx+lw+0.6f,ly+lh+0.6f))-0.5f);},
                 [](float,float,Rgb) {return Rgb{140,146,138};});
    canvas.paint(lx,ly,lx+lw,ly+lh,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{178,186,170};});
    // Icons: System (Desktop on the MC218) has a coloured box, orange on the 5mx and a muted
    // blue-grey on the MC218; a held icon goes dark with an amber glyph. The strip's icons sit in
    // the middle of their areas, the bar's with their names printed right of and below them.
    const Rgb dark{56,60,62},text{36,38,44},held_text{150,80,10};
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=RevoPart::silkscreen)continue;
        const bool down=held.Held(i);
        const float x0=px+k.bounds.x,y0=py+k.bounds.y,x1=x0+k.bounds.w,y1=y0+k.bounds.h;
        const bool boxed=k.mark==RevoMark::system || k.mark==RevoMark::desktop;
        if(boxed || down)
            canvas.paint(x0,y0,x1,y1,[](float,float) {return 1.f;},[&](float,float,Rgb) {
                return down ? Rgb{96,100,96} : mc218 ? Rgb{168,182,196} : Rgb{238,114,46};
            });
        const bool bar=k.bounds.y>=g.lcdY+g.lcdHeight;
        const float s=bar ? 0.95f : std::min(1.f,(k.bounds.h-1)/27.f);
        const float cx=bar && !s5 ? x0+17 : (x0+x1)*0.5f,cy=bar && !s5 ? y0+15 : (y0+y1)*0.5f;
        canvas.paint(cx-14*s,cy-13*s,cx+14*s,cy+13*s,[&](float x,float y) {
            return canvas.edge(revoIcon(k.mark,(x-cx)/s,(y-cy)/s)*s);
        },[&](float,float,Rgb) {return down ? revoGlow : dark;});
        if(!bar)continue;
        if(s5) {
            // White names on the bezel under the panel, Extras and its triangle in orange.
            const bool extras=k.mark==RevoMark::extras;
            const Rgb ink=down ? revoGlow : extras ? Rgb{240,130,40} : Rgb{232,232,234};
            const float size=std::min(0.95f,(x1-x0-(extras ? 14 : 4))/std::max(1.f,revoTextWidth(k.legend,1)));
            const float tw=revoTextWidth(k.legend,size),tx=extras ? cx-5 : cx,ty=py+ph+4;
            paintRevoText(canvas,k.legend,tx,ty,size,ink);
            if(extras)
                canvas.paint(tx+tw*0.5f+1,ty-1,tx+tw*0.5f+10,ty+7,[&](float x,float y) {
                    const float ax=tx+tw*0.5f+5.5f,ay=ty+3;
                    return canvas.edge(polygon<3>(x-ax,y-ay,{{{0,-3},{3.4f,2.8f},{-3.4f,2.8f}}}));
                },[&](float,float,Rgb) {return ink;});
            continue;
        }
        const bool extras=k.mark==RevoMark::extras && !mc218;
        const float size=std::min(0.95f,(x1-x0-34)/std::max(1.f,revoTextWidth(k.legend,1)));
        const float tw=revoTextWidth(k.legend,size),tx=std::min(x1-3-tw*0.5f-(extras ? 9 : 0),x0+32+tw*0.5f),ty=y0+22;
        paintRevoText(canvas,k.legend,tx,ty,size,down ? held_text : text);
        if(extras)
            // A small red triangle after Extras.
            canvas.paint(tx+tw*0.5f+1,ty-1,tx+tw*0.5f+10,ty+7,[&](float x,float y) {
                const float ax=tx+tw*0.5f+5.5f,ay=ty+3;
                return canvas.edge(polygon<3>(x-ax,y-ay,{{{0,-3},{3.4f,2.8f},{-3.4f,2.8f}}}));
            },[&](float,float,Rgb) {return down ? held_text : Rgb{214,52,36};});
    }
    // Thin printed lines between the LCD and the strip and bar.
    canvas.paint(px,py,px+pw,py+ph,[&](float x,float y) {
        const float v=std::fabs(x-lx+2.5f),h=std::fabs(y-(ly+lh+2.5f));
        const float d=std::min(y<=ly+lh+2.5f ? v : 1e9f,h);
        return canvas.edge(d-0.35f)*0.7f;
    },[](float,float,Rgb) {return Rgb{120,128,124};});
    // A plain badge plate in the middle of the strip, and on the 5mx the memory size at its left.
    const float bw=44,bx=W*0.5f-bw*0.5f;
    const SDL_Rect badge{int(bx),7,int(bw),12};
    canvas.paint(badge.x-1,badge.y-1,badge.x+badge.w+1,badge.y+badge.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(badge,1.5f,x,y));
    },[&](float,float y,Rgb) {
        return mc218 || s5 ? mix(Rgb{150,152,158},Rgb{126,128,134},clamp01((y-badge.y)/badge.h))
                     : mix(Rgb{244,244,246},Rgb{200,202,208},clamp01((y-badge.y)/badge.h));
    });
    if(!mc218 && !s5) {
        const SDL_Rect size{int(px)+6,7,30,12};
        canvas.paint(size.x-1,size.y-1,size.x+size.w+1,size.y+size.h+1,[&](float x,float y) {
            return canvas.edge(std::fabs(box(x,y,size.x,size.y,size.x+size.w,size.y+size.h))-0.5f);
        },[](float,float,Rgb) {return Rgb{44,46,52};});
        paintRevoText(canvas,revoFiveMxPro(variant) ? "24MB" : "16MB",size.x+size.w*0.5f,size.y+3,0.9f,Rgb{30,32,38});
    }
    // Recorder buttons: round buttons in shallow wells, marked record, play and stop.
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=RevoPart::lid)continue;
        const bool down=held.Held(i);
        // A small pill in a dark recess, filling the button's area.
        const SDL_Rect& b=k.bounds;
        const float cx=b.x+b.w*0.5f,cy=b.y+b.h*0.5f,r=b.h*0.5f-1;
        const SDL_Rect cap{b.x+1,b.y+1,b.w-2,b.h-2};
        canvas.paint(b.x-2,b.y-2,b.x+b.w+2,b.y+b.h+3,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(b,r+1,x,y)-1);
        },[&](float,float y,Rgb p) {return mix(p*0.62f,p*1.05f,clamp01((y-b.y)/b.h));});
        canvas.paint(cap.x-1,cap.y-1,cap.x+cap.w+1,cap.y+cap.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(cap,r,x,y-(down ? 0.6f : 0)));
        },[&](float x,float y,Rgb) {
            const float lit=clamp01(1-std::hypot((x-cx)*0.5f,y-cy+4)/12);
            const Rgb base{70,71,76};
            const Rgb c=base+Rgb{60,60,60}*lit;
            return down ? c*0.7f : c;
        });
        const Rgb ink=down ? revoGlow : k.mark==RevoMark::record ? Rgb{214,40,32} : Rgb{30,31,36};
        canvas.paint(cx-6,cy-6,cx+6,cy+6,[&](float x,float y) {
            const float u=x-cx,v=y-cy;
            if(k.mark==RevoMark::record)return canvas.edge(std::hypot(u,v)-3.6f);
            if(k.mark==RevoMark::play)return canvas.edge(polygon<3>(u,v,{{{-2.8f,-4},{4,0},{-2.8f,4}}}));
            return canvas.edge(box(u,v,-3.2f,-3.2f,3.2f,3.2f));
        },[&](float,float,Rgb) {return ink;});
    }
    // The hinge along the bottom when the keyboard is below.
    if(keyboardBelow)
        canvas.paint(0,H-5,W,H,[&](float,float y) {return clamp01((y-(H-5))/4.f)*0.6f;},[](float,float,Rgb) {return Rgb{10,10,12};});
}

// Splits "a\nb" into its lines.
std::pair<std::string,std::string> revoLines(const char* text) {
    const char* nl=std::strchr(text,'\n');
    return nl ? std::pair{std::string(text,nl),std::string(nl+1)} : std::pair{std::string(text),std::string()};
}

// The Osaris's lid: slate navy round a 440x200 touch panel whose zones left and right of the LCD
// are printed grey boxes in a pale mint frame, each with its icon at the right and its name in
// small capitals at the lower left (System has only its icon), a plain badge plate in the top
// bezel and a slim hinge barrel along the bottom.
void paintOsarisLid(Canvas& canvas, RevoVariant variant, const RevoArt& art, const RevoKeysHeld& held, bool keyboardBelow) {
    const auto& g=revoGeometryOsaris;
    const float W=g.bodyWidth,H=g.lidHeight;
    paintRevoBody(canvas,revoBodyLook(variant),W,H,14,keyboardBelow ? 2.f : 14.f);
    const float px=g.panelX,py=g.panelY,pw=g.digitiserWidth,ph=g.digitiserHeight;
    const SDL_Rect glass{int(px)-3,int(py)-3,int(pw)+6,int(ph)+6};
    canvas.paint(glass.x-2,glass.y-2,glass.x+glass.w+2,glass.y+glass.h+2,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(glass,3,x,y));
    },[](float,float,Rgb) {return Rgb{24,28,40};});
    // The zones' mint frame.
    canvas.paint(px,py,px+pw,py+ph,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return mix(Rgb{196,226,212},Rgb{180,212,198},clamp01((y-py)/ph))+Rgb{2,2,2}*speckle(x,y);
    });
    const float lx=px+g.lcdX,ly=py+g.lcdY,lw=g.lcdWidth,lh=g.lcdHeight;
    canvas.paint(lx-1,ly,lx+lw+1,ly+lh,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{40,46,52};});
    canvas.paint(lx,ly,lx+lw,ly+lh,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{150,160,146};});
    const Rgb ink{44,46,52};
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=RevoPart::silkscreen)continue;
        const bool down=held.Held(i);
        const float x0=px+k.bounds.x,y0=py+k.bounds.y;
        const SDL_Rect zone{int(x0)+4,int(y0)+3,k.bounds.w-8,k.bounds.h-6};
        canvas.paint(zone.x-1,zone.y-1,zone.x+zone.w+1,zone.y+zone.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(zone,1.5f,x,y));
        },[&](float x,float y,Rgb) {
            const Rgb c=mix(Rgb{190,192,196},Rgb{168,170,176},clamp01((y-zone.y)/zone.h))+Rgb{2,2,2}*speckle(x,y);
            return down ? Rgb{96,100,104} : c;
        });
        const bool system=k.mark==RevoMark::system;
        const float s=system ? 0.95f : 0.62f;
        const float cx=system ? zone.x+zone.w*0.5f : zone.x+zone.w-12,cy=system ? zone.y+zone.h*0.5f : zone.y+12;
        canvas.paint(cx-14*s,cy-13*s,cx+14*s,cy+13*s,[&](float x,float y) {
            return canvas.edge(revoIcon(k.mark,(x-cx)/s,(y-cy)/s)*s);
        },[&](float,float,Rgb) {return down ? revoGlow : ink;});
        if(!*k.legend)continue;
        const auto [a,b]=revoLines(k.legend);
        const float room=zone.w-4.f;
        const float size=std::min(0.56f,room/std::max(1.f,std::max(revoTextWidth(a.c_str(),1),revoTextWidth(b.c_str(),1))));
        const Rgb text=down ? revoGlow : ink;
        // Left-aligned, low in the zone; two lines stack upwards.
        auto line=[&](const std::string& t,float ty) {
            paintRevoText(canvas,t.c_str(),zone.x+3+revoTextWidth(t.c_str(),size)*0.5f,ty,size,text);
        };
        const float last=zone.y+zone.h-7.5f;
        if(b.empty())line(a,last);
        else {line(a,last-6);line(b,last);}
    }
    // A plain badge plate centred in the top bezel.
    const SDL_Rect badge{int(W*0.5f)-40,6,80,12};
    canvas.paint(badge.x-1,badge.y-1,badge.x+badge.w+1,badge.y+badge.h+1,[&](float x,float y) {
        return canvas.edge(ellipse(x-(badge.x+badge.w*0.5f),y-(badge.y+badge.h*0.5f),badge.w*0.5f,badge.h*0.5f)-0.2f);
    },[&](float,float y,Rgb) {return mix(Rgb{58,62,74},Rgb{30,32,40},clamp01((y-badge.y)/badge.h));});
    // The hinge barrel under the panel, rounded ends and a soft highlight along it.
    const SDL_Rect barrel{24,int(py+ph)+6,int(W)-48,int(H)-int(py+ph)-9};
    canvas.paint(barrel.x-1,barrel.y-3,barrel.x+barrel.w+1,barrel.y+barrel.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(barrel,5,x,y));
    },[&](float x,float y,Rgb) {
        const float t=clamp01((y-barrel.y)/barrel.h);
        const float lit=1-std::fabs(t-0.35f)*2.2f;
        return mix(Rgb{30,34,48},Rgb{70,78,104},clamp01(lit))+Rgb{3,3,3}*speckle(x,y);
    });
    for(float sx : {float(barrel.x+46),float(barrel.x+barrel.w-46)})
        canvas.paint(sx-1,barrel.y,sx+1,barrel.y+barrel.h,[&](float x,float) {return canvas.edge(std::fabs(x-sx)-0.4f)*0.7f;},
                     [](float,float,Rgb) {return Rgb{18,20,28};});
    if(keyboardBelow)
        canvas.paint(0,H-3,W,H,[&](float,float y) {return clamp01((y-(H-3))/2.f)*0.6f;},[](float,float,Rgb) {return Rgb{10,10,12};});
}

// The Geofox One's lid: black plastic round the 640x320 LCD, no touch panel or printed icons.
void paintGeofoxLid(Canvas& canvas, RevoVariant variant, bool keyboardBelow) {
    const auto& g=revoGeometryGeofox;
    const float W=g.bodyWidth,H=g.lidHeight;
    paintRevoBody(canvas,revoBodyLook(variant),W,H,16,keyboardBelow ? 2.f : 16.f);
    const float lx=g.panelX,ly=g.panelY,lw=g.lcdWidth,lh=g.lcdHeight;
    // A stepped bezel: a darker recess round the glass.
    const SDL_Rect recess{int(lx)-14,int(ly)-12,int(lw)+28,int(lh)+24};
    canvas.paint(recess.x-2,recess.y-2,recess.x+recess.w+2,recess.y+recess.h+2,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(recess,5,x,y));
    },[&](float,float y,Rgb) {return mix(Rgb{20,20,23},Rgb{36,37,41},clamp01((y-recess.y)/recess.h));});
    canvas.paint(lx-2,ly-2,lx+lw+2,ly+lh+2,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{12,12,14};});
    canvas.paint(lx,ly,lx+lw,ly+lh,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{150,158,138};});
    if(keyboardBelow)
        canvas.paint(0,H-5,W,H,[&](float,float y) {return clamp01((y-(H-5))/4.f)*0.6f;},[](float,float,Rgb) {return Rgb{8,8,10};});
}

// The Geofox One's keyboard half: black plastic with the hinge pods along the top and a dark grey
// touchpad in a recessed frame between them. Mid grey keys with black legends, the shifted ones
// small at the upper left; Esc, Fn, Ctrl, Tab, Shift, Enter and Del dark with white legends, Fn's
// in orange; the arrows grey with white arrows. Small words printed above keys in orange (the
// key's Fn legend). Blank grey oval app keys with their icons printed beside them, red for IrDA and
// Backlight; a green power key; dark Extras to System keys; the keypad's operators, AC and C dark.
void paintGeofoxKeyboard(Canvas& canvas, RevoVariant variant, const RevoArt& art, const RevoKeysHeld& held) {
    const auto& g=revoGeometryGeofox;
    const float W=g.bodyWidth,H=g.keyboardHeight;
    paintRevoBody(canvas,revoKeyboardLook(variant),W,H,2,18);
    // Hinge pods: rounded black cylinders at the top corners, lit along their upper half.
    for(const SDL_Rect b : {SDL_Rect{8,0,236,30},SDL_Rect{536,0,236,30}}) {
        canvas.paint(b.x-1,b.y,b.x+b.w+1,b.y+b.h+4,[&](float x,float y) {
            return clamp01(1-deviceRoundedDistance(b,12,x,y-2)/3.f)*0.6f;
        },[](float,float,Rgb) {return Rgb{6,6,8};});
        canvas.paint(b.x-1,b.y,b.x+b.w+1,b.y+b.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(b,12,x,y));
        },[&](float x,float y,Rgb) {
            const float lit=1-std::fabs(clamp01((y-b.y)/b.h)-0.35f)*2;
            return mix(Rgb{24,24,27},Rgb{70,71,76},clamp01(lit))+Rgb{3,3,3}*speckle(x,y);
        });
    }
    canvas.paint(244,0,536,8,[&](float,float y) {return clamp01(1-y/7.f)*0.7f;},[](float,float,Rgb) {return Rgb{6,6,8};});
    // Touchpad: dark grey in a recessed frame.
    const SDL_Rect frame=revoGeofoxTouchpadFrame,pad=revoGeofoxTouchpad;
    canvas.paint(frame.x-1,frame.y-1,frame.x+frame.w+1,frame.y+frame.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(frame,7,x,y));
    },[&](float,float y,Rgb) {return mix(Rgb{14,14,16},Rgb{40,41,45},clamp01((y-frame.y)/frame.h));});
    canvas.paint(pad.x-1,pad.y-1,pad.x+pad.w+1,pad.y+pad.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(pad,4,x,y));
    },[&](float x,float y,Rgb) {
        return mix(Rgb{92,94,98},Rgb{80,82,86},clamp01((y-pad.y)/pad.h))+Rgb{2,2,2}*speckle(x,y);
    });
    const RevoKeyLook grey=revoKeyLook(variant);
    const RevoKeyLook dark{grey.scale,{70,71,76},{14,14,16},{50,51,55},{38,39,43},{236,236,238},{210,210,214}};
    RevoKeyLook arrows=grey;arrows.ink=arrows.minor=Rgb{244,244,246};
    auto small=[](RevoKeyLook look) {look.scale=0.82f;return look;};
    const Rgb printed{214,216,220},label{226,150,60};
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        const std::string_view name=k.name;
        const bool down=held.Held(i);
        const SDL_Rect& b=k.bounds;
        const float cx=b.x+b.w*0.5f,cy=b.y+b.h*0.5f;
        // Printed icons stay as they are while the key is held.
        auto icon=[&](float ix,float iy,float scale,Rgb colour) {
            canvas.paint(ix-14*scale,iy-13*scale,ix+14*scale,iy+13*scale,[&](float x,float y) {
                return canvas.edge(revoIcon(k.mark,(x-ix)/scale,(y-iy)/scale)*scale);
            },[&](float,float,Rgb) {return colour;});
        };
        // A rounded pill or disc with a soft shadow, lit from above.
        auto pill=[&](const SDL_Rect& r,float radius,Rgb top,Rgb bottom) {
            canvas.paint(r.x-2,r.y-1,r.x+r.w+2,r.y+r.h+4,[&](float x,float y) {
                return clamp01(1-deviceRoundedDistance(r,radius,x,y-1.5f)/2.5f)*0.6f;
            },[](float,float,Rgb) {return Rgb{4,4,6};});
            canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+1,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(r,radius,x,y-(down ? 0.6f : 0)));
            },[&](float x,float y,Rgb) {
                const Rgb c=mix(top,bottom,clamp01((y-r.y)/r.h))+Rgb{2,2,2}*speckle(x,y);
                return down ? c*0.75f : c;
            });
        };
        // The word printed above a key, centred.
        auto above=[&](float size) {
            if(*k.fn)paintRevoText(canvas,k.fn,cx,b.y-6.5f*size-1.2f,size,label);
        };
        if(name=="power") {
            const SDL_Rect r{b.x+3,b.y+3,b.w-6,b.h-6};
            canvas.paint(b.x-1,b.y-1,b.x+b.w+1,b.y+b.h+1,[&](float x,float y) {
                return canvas.edge(std::hypot(x-cx,y-cy)-b.w*0.5f);
            },[](float,float,Rgb) {return Rgb{16,16,18};});
            pill(r,r.w*0.5f,Rgb{40,160,110},Rgb{18,104,70});
            icon(cx,cy+(down ? 0.6f : 0),0.85f,down ? revoGlow : Rgb{232,244,238});
        } else if(name=="irda" || name=="backlight" || name.substr(0,4)=="app-") {
            // A blank teardrop key, its icon printed right of it.
            const SDL_Rect r{b.x+2,b.y+2,b.w-4,b.h-4};
            pill(r,r.h*0.5f,Rgb{150,152,156},Rgb{116,118,122});
            const bool red=name=="irda" || name=="backlight";
            icon(b.x+b.w+16,cy,0.62f,red ? Rgb{200,44,40} : printed);
        } else if(name=="extras" || name=="menu" || name=="zoom" || name=="connect" || name=="system") {
            const SDL_Rect r{b.x+2,b.y+2,b.w-4,b.h-4};
            canvas.paint(r.x-2,r.y-2,r.x+r.w+2,r.y+r.h+2,[&](float x,float y) {
                return canvas.edge(std::fabs(deviceRoundedDistance(r,r.h*0.5f,x,y))-0.6f);
            },[](float,float,Rgb) {return Rgb{120,122,126};});
            pill(r,r.h*0.5f,Rgb{60,61,66},Rgb{36,37,40});
            const float size=std::min(0.62f,(r.w-6)/std::max(1.f,revoTextWidth(k.legend,1)));
            paintRevoText(canvas,k.legend,cx,cy-3.5f*size+(down ? 0.6f : 0),size,down ? revoGlow : Rgb{236,236,238});
            above(0.5f);
        } else if(name.substr(0,4)=="pad-") {
            const bool op=name=="pad-divide" || name=="pad-times" || name=="pad-minus" || name=="pad-plus" ||
                          name=="pad-ac" || name=="pad-c";
            RevoKeyArt plain=k;plain.fn="";
            paintRevoKey(canvas,plain,down,small(op ? dark : grey));
            above(0.56f);
        } else {
            const bool modifier=name=="esc" || name=="fn" || name=="ctrl" || name=="tab" || name=="lshift" ||
                                name=="rshift" || name=="enter" || name=="del";
            const bool arrow=name=="up" || name=="down" || name=="left" || name=="right";
            RevoKeyLook look=modifier ? dark : arrow ? arrows : grey;
            if(name=="fn")look.ink=Rgb{240,140,40};
            // Shifted legends go small at the upper left; the key draws its main legend alone.
            RevoKeyArt plain=k;plain.fn="";plain.upper="";
            paintRevoKey(canvas,plain,down,look);
            if(*k.upper) {
                const float s=look.scale,size=0.62f*s;
                const float tx=b.x+2*s+5*s+revoTextWidth(k.upper,size)*0.5f;
                paintRevoText(canvas,k.upper,tx,b.y+2*s+3*s+(down ? s : 0),size,down ? revoGlow : look.minor);
            }
            // Contrast spans the comma and full stop keys.
            if(name=="comma") {
                paintRevoText(canvas,k.fn,b.x+b.w,b.y-4.5f,0.5f,label);
            } else above(0.5f);
        }
    }
}

// Microsoft Device Emulator, after the SDK skins: one silver body colour (their brushed metal
// and reflections left out), a thin dark band under the screen, and a pod of silver keys round a
// chrome five-way with plain soft keys either side. The Smartphone's pod is grey, with the keypad below.
const Rgb deSilver{210,211,213},deBand{92,93,97},deInk{40,41,44};
const SilverKeyLook deKeyLook{Rgb{104,105,108},Rgb{238,238,240},Rgb{196,197,200},Rgb{8,8,8},Rgb{236,236,238},
                              deInk,Rgb{92,93,96},1.4f,0.72f};

// Text on a keypad key: the digit large and its letters smaller after it, sharing a baseline.
float deKeypadTextDistance(const char* label, float cx, float baseline, float x, float y) {
    const std::string text(label);
    const auto space=text.find(' ');
    const std::string big=text.substr(0,space),small=space==std::string::npos ? "" : text.substr(space+1);
    const float s1=2.4f,s2=1.8f,gap=small.empty() ? 0 : 8;
    const float w1=tg50TextWidth(big.c_str(),s1),w2=small.empty() ? 0 : tg50TextWidth(small.c_str(),s2);
    const float left=cx-(w1+gap+w2)*0.5f;
    float d=tg50TextDistance(big.c_str(),x-left-w1*0.5f,y-baseline+6*s1,s1)-0.6f*s1;
    if(!small.empty())d=std::min(d,tg50TextDistance(small.c_str(),x-left-w1-gap-w2*0.5f,y-baseline+6*s2,s2)-0.6f*s2);
    return d;
}

void paintDeviceEmulatorControls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                                 const DeviceControlView& view) {
    const bool smartphone=profile.style==DeviceControlStyle::deviceEmulatorSmartphone;
    const float W=profile.width,H=float(deviceControlsUnits(profile,view)),c=W*0.5f;
    const float band=8,corner=smartphone ? 40 : 28;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto all=[](float,float) {return 1.f;};
    // The body runs on from the screen's frame and rounds off at its lower corners.
    canvas.paint(0,0,W,H,all,[](float,float,Rgb) {return ipaqBackground;});
    const SDL_Rect body{0,-int(corner)-2,int(W),int(H+corner)};
    auto db=[&](float x,float y) {return deviceRoundedDistance(body,corner,x,y);};
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(db(x,y));},[&](float x,float y,Rgb) {
        Rgb c=y<band ? deBand : deSilver+Rgb{2,2,2}*speckle(x,y*0.25f);
        if(y<band)c=mix(Rgb{66,67,70},deBand,y/band);
        // The body rolls away at its outline.
        return c*(1-0.25f*clamp01(1+db(x,y)/6));
    });
    // A lit edge where the band meets the body.
    canvas.paint(0,band-2,W,band+3,[&](float x,float y) {return canvas.edge(std::fabs(y-band-0.6f)-0.6f)*canvas.edge(db(x,y)+2);},
                 [](float,float,Rgb) {return Rgb{238,238,240};});

    // The pod behind the keys: a rim of light metal in a dark outline. The numbered bars' pod runs
    // across all four numbered keys.
    const bool numbered=std::any_of(profile.buttons,profile.buttons+profile.count,
                                    [](const DeviceButton& b) {return b.key==deviceEmulatorButton3;});
    const SDL_Rect pod=smartphone ? SDL_Rect{int(c)-140,18,280,188} :
                       numbered ? SDL_Rect{int(c)-224,18,448,122} : SDL_Rect{int(c)-130,20,260,120};
    const float podCorner=smartphone ? 26 : numbered ? 20 : 18;
    auto dp=[&](float x,float y) {return deviceRoundedDistance(pod,podCorner,x,y);};
    const float px0=pod.x-4,py0=pod.y-4,px1=pod.x+pod.w+4,py1=pod.y+pod.h+6;
    canvas.paint(px0,py0,px1,py1,[&](float x,float y) {return clamp01((2-dp(x,y-2))/4)*0.3f;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(px0,py0,px1,py1,[&](float x,float y) {return canvas.edge(dp(x,y)-1.4f);},
                 [](float,float,Rgb) {return Rgb{70,71,75};});
    const Rgb podFace=smartphone ? Rgb{172,173,176} : Rgb{226,227,229};
    canvas.paint(px0,py0,px1,py1,[&](float x,float y) {return canvas.edge(dp(x,y));},[&](float x,float y,Rgb) {
        // A bright line just inside the outline, then the face.
        return mix(podFace,Rgb{246,246,248},canvas.edge(std::fabs(dp(x,y)+1.5f)-0.7f)*0.8f);
    });

    // Plain silver keys; Talk and End have green and red handsets, keypad keys their legends.
    auto key=[&](const SDL_Rect& r,float corner,KeyId id,DeviceControlIcon icon,const char* label) {
        const bool held=id!=keyInvalid && down(id);
        const bool coloured=icon==DeviceControlIcon::phone || icon==DeviceControlIcon::phoneEnd;
        const bool text=icon==DeviceControlIcon::legend;
        paintSilverKey(canvas,r,corner,held,icon,smartphone ? 1.5f : 1.2f,deKeyLook,id!=keyInvalid && !coloured && !text);
        const float sink=held ? 0.7f : 0,kcx=r.x+r.w*0.5f,kcy=r.y+r.h*0.5f+sink;
        if(coloured) {
            // End's handset is Talk's turned over, hung up.
            const bool end=icon==DeviceControlIcon::phoneEnd;
            const Rgb ink=end ? Rgb{184,48,48} : Rgb{58,132,22};
            const float k=smartphone ? 1.5f : 1.25f,reach=12*k,ca=end ? -0.7071f : 1,sa=end ? 0.7071f : 0;
            canvas.paint(kcx-reach,kcy-reach,kcx+reach,kcy+reach,[&](float x,float y) {
                const float u=(x-kcx)/k,v=(y-kcy)/k;
                return canvas.edge(iconDistance(DeviceControlIcon::phone,u*ca+v*sa,v*ca-u*sa)*k-0.7f*k);
            },[&](float,float,Rgb) {return held ? ink*0.6f : ink;});
        } else if(text && label) {
            const float baseline=kcy+7.5f;
            canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
                return canvas.edge(deKeypadTextDistance(label,kcx,baseline,x,y));
            },[&](float,float,Rgb) {return held ? deKeyLook.inkHeld : deKeyLook.ink;});
        }
    };
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(deviceNavigatorButton(profile,b) || !deviceControlShown(b,view))continue;
        // The soft keys are plain.
        const bool soft=b.key==deviceEmulatorKey(0) || b.key==deviceEmulatorKey(1);
        key(b.bounds,b.corner,b.key,b.icon,soft ? nullptr : b.label);
    }
    // Classic has blank plates where the phone keys go.
    const bool phone=std::any_of(profile.buttons,profile.buttons+profile.count,
                                 [](const DeviceButton& b) {return b.key==deviceEmulatorKey(2);});
    if(!smartphone && !phone && !numbered) {
        key({int(c)-124,82,64,52},6,keyInvalid,DeviceControlIcon::legend,nullptr);
        key({int(c)+60,82,64,52},6,keyInvalid,DeviceControlIcon::legend,nullptr);
    }

    // The chrome five-way with its Enter key and small printed arrows.
    paintNavigator(canvas,profile,0,pressed,{Rgb{66,68,72},Rgb{252,252,253},Rgb{150,152,156},Rgb{226,227,230},
                                             Rgb{192,193,197},Rgb{255,255,255},smartphone ? 9.f : 7.f,0.35f,0.12f,0.72f,
                                             Rgb{92,94,98},Rgb{240,240,242},Rgb{184,185,189},Rgb{255,255,255}});
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(!deviceNavigatorButton(profile,b) || b.key==keyIdSelect)continue;
        const float tx=b.bounds.x+b.bounds.w*0.5f,ty=b.bounds.y+b.bounds.h*0.5f,s=smartphone ? 5 : 4;
        const float dx=b.key==keyIdLeft ? -1 : b.key==keyIdRight ? 1 : 0,dy=b.key==keyIdUp ? -1 : b.key==keyIdDown ? 1 : 0;
        const std::array<std::array<float,2>,3> tri{{{tx+dx*s,ty+dy*s},{tx-dx*s*0.6f-dy*s,ty-dy*s*0.6f+dx*s},
                                                     {tx-dx*s*0.6f+dy*s,ty-dy*s*0.6f-dx*s}}};
        const bool held=down(b.key);
        canvas.paint(tx-2*s,ty-2*s,tx+2*s,ty+2*s,[&](float x,float y) {return canvas.edge(polygon(x,y,tri));},
                     [&](float,float,Rgb) {return held ? Rgb{96,98,102} : Rgb{150,152,156};});
    }
}

// CLIE Handheld Engine models: the UX50 and UX40 clamshells, the TH55 and the VZ90.

// What's printed on and under each UX keyboard key, in uxKey order: the face, a second symbol,
// the blue symbol under the key and a drawn mark for keys without words. The Blue shift key is a
// blue dot (uxBlueShift).
const Tg50Legend uxLegends[uxKeyCount]={
    {"1","","!","",Tg50Mark::none},{"2","","\"","",Tg50Mark::none},{"3","","#","",Tg50Mark::none},
    {"4","","$","",Tg50Mark::none},{"5","","%","",Tg50Mark::none},{"6","","&","",Tg50Mark::none},
    {"7","","'","",Tg50Mark::none},{"8","","(","",Tg50Mark::none},{"9","",")","",Tg50Mark::none},
    {"0","","~","",Tg50Mark::none},{"BS","","Del","",Tg50Mark::none},
    {"Q","","","",Tg50Mark::none},{"W","","","",Tg50Mark::none},{"E","","","",Tg50Mark::none},
    {"R","","","",Tg50Mark::none},{"T","","","",Tg50Mark::none},{"Y","","","",Tg50Mark::none},
    {"U","","","",Tg50Mark::none},{"I","","","",Tg50Mark::none},{"O","","","",Tg50Mark::none},
    {"P","","","",Tg50Mark::none},
    {"@","","","",Tg50Mark::none},{"A","","","",Tg50Mark::none},{"S","","","",Tg50Mark::none},
    {"D","","","",Tg50Mark::none},{"F","","","",Tg50Mark::none},{"G","","","",Tg50Mark::none},
    {"H","","","",Tg50Mark::none},{"J","","","",Tg50Mark::none},{"K","","","",Tg50Mark::none},
    {"L","","","",Tg50Mark::none},
    {"Shift","","","",Tg50Mark::none},{"Z","","","",Tg50Mark::none},{"X","","","",Tg50Mark::none},
    {"C","","-","",Tg50Mark::none},{"V","","+","",Tg50Mark::none},{"B","","/","",Tg50Mark::none},
    {"N","","\\","",Tg50Mark::none},{"M","","=","",Tg50Mark::none},{"","","","",Tg50Mark::up},
    {"","","","",Tg50Mark::enter},
    {"Ctrl","","","",Tg50Mark::none},{"Tab","","","",Tg50Mark::none},{"","","","",Tg50Mark::none},
    {"Space","","","",Tg50Mark::none},{",",";","","",Tg50Mark::none},{".",":","","",Tg50Mark::none},
    {"","","","",Tg50Mark::left},{"","","","",Tg50Mark::down},{"","","","",Tg50Mark::right},
};
constexpr int uxBlueShift=43;
// Brushed metal: base*shade with fine speckle and soft streaks along x.
Rgb hheMetal(Rgb base, float x, float y, float shade, float grain=1) {
    return base*shade+(Rgb{4,4,4}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*4.3f+std::sin(x*0.05f)*1.3f))*grain;
}
void hheText(Canvas& canvas, const char* t, float tx, float ty, float size, float weight, Rgb colour) {
    const float hw=tg50TextWidth(t,size)*0.5f+2;
    canvas.paint(tx-hw,ty-2*size,tx+hw,ty+8*size+1,[&](float x,float y) {
        return canvas.edge(tg50TextDistance(t,x-tx,y-ty,size)-weight);
    },[&](float,float,Rgb) {return colour;});
}
// One of the shared line icons centred on (cx,cy) at scale k.
void hheIcon(Canvas& canvas, DeviceControlIcon icon, float cx, float cy, float k, float weight, Rgb colour) {
    canvas.paint(cx-11*k,cy-11*k,cx+11*k,cy+11*k,[&](float x,float y) {
        return canvas.edge(iconDistance(icon,(x-cx)/k,(y-cy)/k)*k-weight);
    },[&](float,float,Rgb) {return colour;});
}
// A rounded rectangle filled with colour(x,y,d), d its signed distance.
template <class Colour>
void hheFill(Canvas& canvas, const SDL_Rect& r, float corner, Colour colour, float grow=0) {
    canvas.paint(r.x-grow-1,r.y-grow-1,r.x+r.w+grow+1,r.y+r.h+grow+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(r,corner,x,y)-grow);
    },[&](float x,float y,Rgb) {return colour(x,y,deviceRoundedDistance(r,corner,x,y)-grow);});
}
// A line along a rounded rectangle's outline, offset units outside it.
void hheOutline(Canvas& canvas, const SDL_Rect& r, float corner, float offset, float width, float strength, Rgb colour) {
    canvas.paint(r.x-offset-width-1,r.y-offset-width-1,r.x+r.w+offset+width+1,r.y+r.h+offset+width+1,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(r,corner,x,y)-offset)-width*0.5f)*strength;
    },[&](float,float,Rgb) {return colour;});
}

// Pearl white deck and keys, the blue of the printed symbols.
const Rgb uxBody{222,223,227};
const Rgb uxBlue{62,104,200};
const Rgb uxInk{84,86,94};

// A UX keyboard key: a pearl dome, round or oval, in a thin grey outline with a soft shadow on the
// deck under it, its legend in grey ink, amber while held, and the blue symbol printed under it.
void paintUxKey(Canvas& canvas, const SDL_Rect& r, bool held, const Tg50Legend& legend, bool blueDot) {
    const Rgb glow{226,146,44};
    const float R=std::min(r.w,r.h)*0.5f,sink=held ? 0.8f : 0,cx=r.x+r.w*0.5f,cy=r.y+r.h*0.5f+sink;
    auto d=[&](float x,float y) {return deviceRoundedDistance(r,R,x,y);};
    canvas.paint(r.x-3,r.y-2,r.x+r.w+3,r.y+r.h+5,[&](float x,float y) {
        return canvas.edge(d(x-0.4f,y-2.2f)-1.2f)*0.3f;
    },[](float,float,Rgb) {return Rgb{140,142,150};});
    canvas.paint(r.x-1,r.y-1,r.x+r.w+1,r.y+r.h+1,[&](float x,float y) {return canvas.edge(d(x,y));},
                 [](float,float,Rgb) {return Rgb{150,152,160};});
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {return canvas.edge(d(x,y-sink)+1);},[&](float x,float y,Rgb) {
        // Domed: lightest a little over the centre, greyer towards the rim and its foot.
        const float rx=(x-cx)/(r.w*0.5f),ry=(y-cy+r.h*0.14f)/(r.h*0.5f);
        Rgb c=mix(Rgb{250,250,252},Rgb{208,210,217},clamp01((rx*rx+ry*ry)*0.75f));
        c=mix(c*0.86f,c,clamp01(-(d(x,y-sink)+1)/2.4f));
        return held ? c*0.8f : c;
    });
    // A fine bright rim along the dome's upper edge.
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h*0.5f,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y-sink)+1.8f)-0.4f)*(held ? 0.2f : 0.7f)*clamp01((cy-y)/(r.h*0.4f));
    },[](float,float,Rgb) {return Rgb{255,255,255};});
    const Rgb face=held ? glow : uxInk;
    auto lines=[&](auto distance,Rgb colour) {
        canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {return canvas.edge(distance(x-cx,y-cy)-0.7f);},
                     [&](float,float,Rgb) {return colour;});
    };
    auto arrow=[&](float dx,float dy,float ox,float oy,float len) {
        return [=](float x,float y) {
            const float tx=ox+dx*len*0.5f,ty=oy+dy*len*0.5f,h=3;
            float e=segment(x,y,ox-dx*len*0.5f,oy-dy*len*0.5f,tx,ty);
            e=std::min(e,segment(x,y,tx,ty,tx-dx*h-dy*h,ty-dy*h+dx*h));
            return std::min(e,segment(x,y,tx,ty,tx-dx*h+dy*h,ty-dy*h-dx*h));
        };
    };
    if(blueDot) {
        canvas.paint(cx-7,cy-7,cx+7,cy+7,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-5);},
                     [&](float,float,Rgb) {return held ? glow : uxBlue;});
    } else if(*legend.second) {
        hheText(canvas,legend.face,cx-4,cy-11,1.25f,0.6f,face);
        hheText(canvas,legend.second,cx+4,cy+0.5f,1.25f,0.6f,face);
    } else if(*legend.face) {
        const bool word=std::strlen(legend.face)>1;
        const float size=word ? 1.15f : 1.9f;
        hheText(canvas,legend.face,cx,cy-3*size,size,word ? 0.55f : 0.7f,face);
    }
    switch(legend.mark) {
        case Tg50Mark::up: case Tg50Mark::down: {
            const float dir=legend.mark==Tg50Mark::up ? -1 : 1;
            lines(arrow(0,dir,0,-6,6.5f),face);
            hheText(canvas,dir<0 ? "PgUp" : "PgDn",cx,cy+0.5f,0.8f,0.42f,held ? glow : uxBlue);
            break;
        }
        case Tg50Mark::left: case Tg50Mark::right:
            lines(arrow(legend.mark==Tg50Mark::left ? -1 : 1,0,0,0,11),face);
            break;
        case Tg50Mark::enter:
            lines([&](float x,float y) {
                float e=std::min(segment(x,y,7,-9,7,3),segment(x,y,7,3,-7,3));
                return std::min(e,std::min(segment(x,y,-7,3,-3.6f,-0.4f),segment(x,y,-7,3,-3.6f,6.4f)));
            },face);
            break;
        default: break;
    }
    if(*legend.blue) {
        const bool word=std::strlen(legend.blue)>1;
        hheText(canvas,legend.blue,word ? r.x+r.w-7 : cx,r.y+r.h+3,word ? 0.85f : 1.0f,0.48f,uxBlue);
    }
}

// CLIE UX50 and UX40 in strip units: the pearl deck with its rows of keys on soft ridges, then
// the front edge with the Jog Dial, BACK and the app keys. With the keyboard hidden its rows are
// left out and the front edge drawn straight under the screen.
void paintUxBody(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed, bool keyboard) {
    const float W=profile.width,H=profile.height,kb=float(profile.keyboardHeight);
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    // Pearl, lit from above, rounded lower corners and a light lip along the top.
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return hheMetal(uxBody,x,y,1.01f-0.06f*clamp01(y/H),0.6f);
    });
    paintRoundFoot(canvas,left,right,H,14,clieBackground,true,true);
    canvas.paint(left,0,right,4,[&](float,float y) {return canvas.edge(std::fabs(y-1.2f)-0.7f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{252,252,254};});
    // The deck: one soft ridge under each row of keys, shadowed in the valleys between them, then
    // a step down to the front edge.
    const float rows[]={34,110,183,258,333};
    if(keyboard) {
        canvas.paint(0,0,W,kb+2,[&](float,float y) {return clamp01((kb+2-y)/6);},[&](float,float y,Rgb p) {
            float ridge=0,valley=0;
            for(float rc:rows) {
                ridge=std::max(ridge,std::exp(-std::pow((y-rc+2)/28,2.f)));
                valley=std::max(valley,std::exp(-std::pow((y-rc-36)/5,2.f)));
            }
            return p*(0.93f+0.09f*ridge-0.07f*valley);
        });
    }
    canvas.paint(6,kb-2,W-6,kb+10,[&](float,float y) {return canvas.edge(std::fabs(y-kb-4)-1.2f)*0.6f;},
                 [](float,float,Rgb) {return Rgb{150,152,160};});
    canvas.paint(6,kb-2,W-6,kb+10,[&](float,float y) {return canvas.edge(std::fabs(y-kb-1.5f)-0.6f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{252,252,254};});
    canvas.paint(left,kb+6,right,H,[](float,float) {return 1.f;},[&](float,float y,Rgb p) {
        return p*(0.93f+0.03f*clamp01((y-kb-6)/20));
    });
    if(keyboard)for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::keyboard)continue;
        const int index=b.key-uxKey(0);
        if(index<0 || index>=uxKeyCount)continue;
        paintUxKey(canvas,b.bounds,down(b.key),uxLegends[index],index==uxBlueShift);
    }
    // The Jog Dial's edge: a ridged wheel in a dark slot, the ridges along its axis, lit across
    // its middle. A held part darkens; pressed, the whole wheel sinks.
    const DeviceButton* jog[3]={nullptr,nullptr,nullptr};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key==keyIdJogUp)jog[0]=&b;
        if(b.key==keyIdJogPress)jog[1]=&b;
        if(b.key==keyIdJogDown)jog[2]=&b;
    }
    if(jog[0] && jog[2]) {
        const SDL_Rect wheel{jog[0]->bounds.x,jog[0]->bounds.y,jog[0]->bounds.w,jog[2]->bounds.y+jog[2]->bounds.h-jog[0]->bounds.y};
        const float wy0=wheel.y,wy1=wheel.y+wheel.h,sink=down(keyIdJogPress) ? 0.8f : 0;
        hheFill(canvas,wheel,5,[](float,float,float) {return Rgb{60,62,68};},1.5f);
        hheFill(canvas,{wheel.x+1,wheel.y+1,wheel.w-2,wheel.h-2},4,[&](float,float y,float d) {
            const float t=clamp01((y-wy0-sink)/(wy1-wy0));
            const float ridge=0.84f+0.16f*std::cos((y-sink)*2.1f);
            Rgb c=mix(Rgb{110,112,120},Rgb{236,238,242},std::pow(std::sin(t*3.14159265f),0.8f))*ridge;
            c=mix(c*0.7f,c,clamp01(-d/2));
            for(int part=0;part<3;++part)
                if(jog[part] && down(jog[part]->key) && y>=jog[part]->bounds.y && y<jog[part]->bounds.y+jog[part]->bounds.h)
                    c=c*0.7f;
            return c;
        });
        // Up and down marks printed beside it.
        const float mx=wheel.x+wheel.w+10;
        for(int dir:{-1,1}) {
            const float my=wheel.y+wheel.h*0.5f+dir*8;
            const std::array<std::array<float,2>,3> t{{{mx-3.4f,my-dir*2},{mx+3.4f,my-dir*2},{mx,my+dir*2.6f}}};
            canvas.paint(mx-5,my-5,mx+5,my+5,[&](float x,float y) {return canvas.edge(polygon(x,y,t));},
                         [](float,float,Rgb) {return uxInk;});
        }
    }
    // BACK and the app keys: flat pearl keys in a grey outline, the icon or word on each.
    const SilverKeyLook keys{Rgb{150,152,160},Rgb{252,252,254},Rgb{222,224,230},Rgb{8,8,10},Rgb{255,255,255},
                             uxInk,Rgb{60,62,70},0.9f,0.74f,0.12f};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || b.icon==DeviceControlIcon::up || b.icon==DeviceControlIcon::select ||
           b.icon==DeviceControlIcon::down)continue;
        const bool back=b.key==keyIdBack;
        paintSilverKey(canvas,b.bounds,deviceButtonCorner(profile,b),down(b.key),b.icon,0.95f,keys,!back);
        if(back)hheText(canvas,"BACK",b.bounds.x+b.bounds.w*0.5f,b.bounds.y+b.bounds.h*0.5f-3.2f+(down(b.key) ? 0.7f : 0),
                        0.8f,0.45f,down(b.key) ? Rgb{60,62,70} : uxInk);
    }
}
void paintUxControls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                     const DeviceControlView& view) {
    if(view.keyboard || profile.keyboardHeight<=0) {
        paintUxBody(canvas,profile,pressed,true);
        return;
    }
    // Above the keyboard as drawn, then the rows after it moved up over its place.
    const float kt=float(deviceKeyboardTop(profile)),kh=float(profile.keyboardHeight);
    if(kt>0) {
        canvas.clipBottom=kt;
        paintUxBody(canvas,profile,pressed,false);
        canvas.clipBottom=1e9f;
    }
    canvas.originY-=kh;
    canvas.clipTop=kt+kh;
    paintUxBody(canvas,profile,pressed,false);
    canvas.clipTop=-1e9f;
    canvas.originY+=kh;
}

// CLIE PEG-TH55, drawn like the T415: no frame round the LCD, the charcoal strip below it with
// the four small square keys set into it, their icons on them. The side tab canvas (sidebar) is
// the same charcoal beside the LCD with the Jog Dial and Back.
const Rgb th55Body{40,40,44};
inline Rgb th55Metal(float x, float y, float H) {return hheMetal(th55Body,x,y,1.08f-0.16f*std::pow(clamp01(y/H),1.2f),0.8f);}

void paintTh55Controls(Canvas& canvas, const DeviceControlProfile& profile, int width, DeviceKeyMask pressed,
                       bool besideTab=false) {
    const float H=profile.height;
    const int ox=(width-profile.width)/2;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    // Charcoal metal with fine horizontal brushing, lit from above.
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return th55Metal(x,y,H);
    });
    paintRoundFoot(canvas,left,right,H,clieFootRadius,clieBackground,!besideTab,true);
    // A dark line under the LCD and a faint light edge round the foot.
    canvas.paint(left,0,right,3,[&](float,float y) {return canvas.edge(std::fabs(y-0.8f)-0.8f);},
                 [](float,float,Rgb) {return Rgb{14,14,16};});
    canvas.paint(left,0,right,H,[&](float x,float y) {
        const SDL_Rect foot{int(left)-(besideTab ? 40 : 0),-20,int(right-left)+(besideTab ? 40 : 0),int(H)+20};
        return canvas.edge(std::fabs(deviceRoundedDistance(foot,clieFootRadius,x,y)+1.2f)-0.6f)*0.6f*clamp01((y-H+24)/12);
    },[](float,float,Rgb) {return Rgb{96,96,104};});
    // The four keys, each set into a dark slot in the body, lit along the top, its icon on it.
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main)continue;
        SDL_Rect k=b.bounds;k.x+=ox;
        const bool held=down(b.key);
        const float sink=held ? 0.8f : 0,corner=deviceButtonCorner(profile,b);
        hheFill(canvas,k,corner,[](float,float,float) {return Rgb{6,6,8};},2);
        hheOutline(canvas,k,corner,2.6f,0.9f,0.5f,Rgb{100,100,108});
        hheFill(canvas,{k.x,int(k.y+sink),k.w,k.h},corner,[&](float,float y,float d) {
            const float t=clamp01((y-k.y-sink)/k.h);
            Rgb c=mix(Rgb{66,66,72},Rgb{34,34,38},t);
            c=mix(Rgb{112,112,120},c,clamp01((-d-0.3f)/1.6f*(1-t)+t*1.5f));
            return held ? c*0.62f : c;
        });
        hheIcon(canvas,b.icon,k.x+k.w*0.5f,k.y+k.h*0.5f+sink,0.82f,0.55f,held ? Rgb{120,122,128} : Rgb{196,198,204});
    }
}

// CLIE PEG-VZ90: the silver panel under the OLED with its keys and the disc jog.
const Rgb vz90Silver{204,206,211};
const Rgb vz90Blue{58,112,214};

// The VZ90's printed key marks: Movie's film frame, the Data key's stacked cards, Photo's picture;
// the others are the shared icons.
float vz90Glyph(const DeviceButton& b, float x, float y) {
    if(b.key==keyIdHard1) {
        float d=std::fabs(box(x,y,-7,-5,7,5));
        for(float hx:{-4.5f,-1.5f,1.5f,4.5f})for(float hy:{-3.2f,3.2f})d=std::min(d,std::fabs(box(x,y,hx-0.6f,hy-0.6f,hx+0.6f,hy+0.6f)));
        return d;
    }
    if(b.key==keyIdHard3)
        return std::min(std::fabs(box(x,y,-6,-2,4,6)),std::max(std::fabs(box(x,y,-3,-6,7,2)),-box(x,y,-6.8f,-2.8f,4.8f,6.8f)));
    if(b.key==keyIdHard4) {
        float d=std::fabs(box(x,y,-7,-5,7,5));
        d=std::min(d,std::min(segment(x,y,-7,5,-2,-1),segment(x,y,-2,-1,2,3)));
        d=std::min(d,std::min(segment(x,y,1,2,4,-1),segment(x,y,4,-1,7,2)));
        return std::min(d,ring(x,y,3.5f,-2.4f,1.2f));
    }
    return iconDistance(b.icon,x,y);
}

void paintVz90Controls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed, float dial) {
    const float H=profile.height;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    // The silver panel: brushed, lighter at its top edge, rounded lower corners, a darker foot.
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return hheMetal(vz90Silver,x,y,1.04f-0.1f*clamp01(y/H),1.1f);
    });
    paintRoundFoot(canvas,left,right,H,12,clieBackground,true,true);
    canvas.paint(left,0,right,3,[&](float,float y) {return canvas.edge(std::fabs(y-0.8f)-0.7f);},
                 [](float,float,Rgb) {return Rgb{246,247,250};});
    canvas.paint(left,H-8,right,H,[&](float x,float y) {
        return canvas.edge(std::max(H-7-y,deviceRoundedDistance({int(left),-20,int(right-left),int(H)+20},12,x,y)));
    },[&](float x,float y,Rgb) {return hheMetal(Rgb{160,162,168},x,y,1,0.6f);});
    // The keys: pale pills in shallow recesses with a light lip under them, a dot on each face,
    // each mark printed over its key; BACK's word over it.
    const Rgb print{84,86,94};
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.section!=DeviceControlSection::main || deviceDialButton(b) || b.key==keyIdJogPress)continue;
        const SDL_Rect k=b.bounds;
        const bool held=down(b.key);
        const float corner=deviceButtonCorner(profile,b),sink=held ? 0.8f : 0,cx=k.x+k.w*0.5f;
        hheFill(canvas,{k.x-4,k.y-3,k.w+8,k.h+9},corner+4,[&](float,float y,float d) {
            const float t=clamp01((y-k.y+3)/(k.h+9));
            const Rgb c=mix(Rgb{150,152,160},Rgb{246,247,250},t);
            return mix(c*0.95f,c,clamp01(-d/2));
        });
        hheFill(canvas,k,corner,[](float,float,float) {return Rgb{110,112,120};},0.8f);
        hheFill(canvas,{k.x,int(k.y+sink),k.w,k.h},corner,[&](float,float y,float d) {
            const float t=clamp01((y-k.y-sink)/k.h);
            Rgb c=mix(Rgb{250,250,252},Rgb{200,202,210},t*t);
            c=mix(c*0.84f,c,clamp01(-d/1.8f));
            return held ? c*0.74f : c;
        });
        canvas.paint(cx-3,k.y+k.h*0.5f-3+sink,cx+3,k.y+k.h*0.5f+3+sink,[&](float x,float y) {
            return canvas.edge(std::hypot(x-cx,y-k.y-k.h*0.5f-sink)-1.3f);
        },[](float,float,Rgb) {return Rgb{90,92,100};});
        if(b.key==keyIdBack)hheText(canvas,"BACK",cx,float(k.y)-13,0.72f,0.4f,print);
        else {
            const float iy=float(k.y)-12,s=0.62f;
            canvas.paint(cx-9,iy-9,cx+9,iy+9,[&](float x,float y) {
                return canvas.edge(vz90Glyph(b,(x-cx)/s,(y-iy)/s)*s-0.55f);
            },[&](float,float,Rgb) {return print;});
        }
    }
    // The disc jog: a shadow in its well, the blue ring, a pale silver-blue face with notches
    // that turn with it, a raised inner ring and the hub.
    for(size_t i=0;i<profile.count;++i) {
        const auto& b=profile.buttons[i];
        if(b.key!=keyIdJogUp || !deviceDialButton(b))continue;
        const SDL_Rect disc=b.shape;
        const float cx=disc.x+disc.w*0.5f,cy=disc.y+disc.h*0.5f,R=disc.w*0.5f;
        const bool upHeld=down(keyIdJogUp),downHeld=down(keyIdJogDown),pressHeld=down(keyIdJogPress);
        auto r=[&](float x,float y) {return std::hypot(x-cx,y-cy);};
        canvas.paint(cx-R-6,cy-R-6,cx+R+6,cy+R+8,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy-1.5f)-R-3);},
                     [&](float,float y,Rgb) {return mix(Rgb{140,142,150},Rgb{250,250,252},clamp01((y-cy+R*0.2f)/(R*1.2f)));});
        canvas.paint(cx-R-1,cy-R-1,cx+R+1,cy+R+1,[&](float x,float y) {return canvas.edge(r(x,y)-R);},[&](float,float y,Rgb) {
            const float t=clamp01((y-cy+R)/(2*R));
            Rgb c=mix(vz90Blue*1.25f,vz90Blue*0.8f,t);
            if((upHeld && y<cy) || (downHeld && y>=cy))c=c*0.78f;
            return c;
        });
        const float face=R-6;
        canvas.paint(cx-face-1,cy-face-1,cx+face+1,cy+face+1,[&](float x,float y) {return canvas.edge(r(x,y)-face);},[&](float x,float y,Rgb) {
            // Lit from the upper left, with faint turned rings.
            const float lx=(x-cx)/face,ly=(y-cy)/face;
            Rgb c=mix(Rgb{236,240,248},Rgb{182,190,206},clamp01(0.5f+0.45f*(lx*0.5f+ly*0.85f)));
            c=c*(1+0.025f*std::sin(r(x,y)*2.2f));
            if((upHeld && y<cy) || (downHeld && y>=cy))c=c*0.8f;
            return c;
        });
        canvas.paint(cx-face-1,cy-face-1,cx+face+1,cy+face+1,[&](float x,float y) {
            return canvas.edge(std::fabs(r(x,y)-face+0.6f)-0.6f)*0.7f;
        },[](float,float,Rgb) {return Rgb{110,130,170};});
        // Twelve notches round the face and a longer one that marks how far it has turned.
        for(int n=0;n<12;++n) {
            const float a=dial+n*deviceDialNotch-1.5707963f,nx=cx+std::cos(a)*(face-6),ny=cy+std::sin(a)*(face-6);
            const float len=n ? 0.8f : 3.2f,ux=std::cos(a),uy=std::sin(a);
            canvas.paint(nx-6,ny-6,nx+6,ny+6,[&](float x,float y) {
                return canvas.edge(segment(x,y,nx-ux*len,ny-uy*len,nx+ux*len,ny+uy*len)-(n ? 1.1f : 1.3f));
            },[&](float,float,Rgb) {return n ? Rgb{150,160,182} : vz90Blue*0.9f;});
        }
        // Up and down marks at the top and bottom of the face.
        for(int dir:{-1,1}) {
            const float my=cy+dir*(face-17);
            const std::array<std::array<float,2>,3> t{{{cx-3.4f,my-dir*2},{cx+3.4f,my-dir*2},{cx,my+dir*2.6f}}};
            canvas.paint(cx-5,my-5,cx+5,my+5,[&](float x,float y) {return canvas.edge(polygon(x,y,t));},
                         [](float,float,Rgb) {return Rgb{110,118,136};});
        }
        // The raised inner ring.
        const float inner=R*0.62f;
        canvas.paint(cx-inner-3,cy-inner-3,cx+inner+3,cy+inner+3,[&](float x,float y) {
            return canvas.edge(std::fabs(r(x,y)-inner)-2.2f);
        },[&](float x,float y,Rgb) {
            const float a=std::atan2(y-cy,x-cx);
            return mix(Rgb{252,252,255},Rgb{160,168,186},clamp01(0.5f+0.5f*std::sin(a+0.6f)));
        });
        // The hub: a domed silver button; pressed it sinks and darkens.
        const float hub=R*deviceDialHub,sink=pressHeld ? 0.8f : 0;
        canvas.paint(cx-hub-3,cy-hub-3,cx+hub+3,cy+hub+4,[&](float x,float y) {return canvas.edge(r(x,y-1.4f)-hub-1);},
                     [](float,float,Rgb) {return Rgb{120,126,140};});
        canvas.paint(cx-hub-1,cy-hub-1,cx+hub+1,cy+hub+2,[&](float x,float y) {return canvas.edge(r(x,y-sink)-hub);},[&](float x,float y,Rgb) {
            const float lx=(x-cx)/hub,ly=(y-cy-sink)/hub;
            Rgb c=mix(Rgb{252,252,254},Rgb{176,182,196},clamp01(0.4f+0.5f*(lx*0.4f+ly*0.9f)));
            c=mix(c*0.82f,c,clamp01((hub-r(x,y-sink))/2.5f));
            return pressHeld ? c*0.74f : c;
        });
    }
}
}  // namespace

// The dark line the CLIE silkscreens draw along their top edge against the screen, k units a
// silkscreen unit, drawn along y=at going down (across) or x=at going left (down the side), from a to b.
// A CLIE's Jog Dial column, in side tab units, the same on every CLIE but for its colours: the strip's
// body down its foot, the key bar's background as one surface with the key bar beside it (flush with
// the window's edge, open to the right and above, ending at clieColumnFoot with the key bar's corner
// and rim), then the jog keys, the extra control's slot and the strip's rounded lower left corner.
// The strip's top is at stripTop, k side tab units a strip unit; H is the strip's height in the view.
// Above the strip the background keeps the colour of its top row.
void paintClieColumn(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                     float stripTop, float k, float H) {
    const auto style=profile.style;
    const float left=-canvas.originX,right=canvas.w/canvas.s-canvas.originX;
    const float top=-canvas.originY,bottom=canvas.h/canvas.s-canvas.originY;
    const bool oval=clieOvalStyle(style),n6=style==DeviceControlStyle::n610c;
    auto sy=[&](float y) {return (y-stripTop)/k;};
    // The strip's body at strip (x,y).
    auto body=[&](float x,float y) -> Rgb {
        if(style==DeviceControlStyle::sj22 || style==DeviceControlStyle::sl10 || style==DeviceControlStyle::sj33)return clieBlackFaceBody(style,x,y,H);
        if(style==DeviceControlStyle::th55)return th55Metal(x,y,H);
        if(style==DeviceControlStyle::nx70v) {
            const Rgb c=nx70vBody*(1.02f-0.14f*std::pow(clamp01(y/H),1.3f));
            return c+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*4.7f+std::sin(x*0.06f)*1.3f);
        }
        if(deviceNxStyle(style)) {
            const float shade=1.02f-0.14f*std::pow(clamp01(y/H),1.3f);
            const Rgb c=nxLook(style).body*shade;
            return c+Rgb{4,4,4}*speckle(x*0.05f,y*1.5f)+Rgb{2,2,2}*std::sin(y*4.7f+std::sin(x*0.06f)*1.3f);
        }
        const bool groupB = style == DeviceControlStyle::handera330 || style == DeviceControlStyle::legendP168 ||
                            style == DeviceControlStyle::nr70;
        const Rgb b=groupB ? upstreamBMetal(style) : oval ? clieOvalLook(style).body :
                    style==DeviceControlStyle::n710c ? n710cBody : clieT415Body(style);
        return clieT415Metal(b,x,y,H);
    };
    canvas.paint(left,top,right,bottom,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        return body(x/k,std::max(sy(y),0.f));
    });
    // A rounded panel flush with the window's left edge, open to the right and above, ending at strip row foot.
    auto panel=[&](float foot,float radius,Rgb rim,float rimFrom,float rimLength,auto colour) {
        const float x0=left,x1=right+40*k,y0=top-40*k,y1=stripTop+foot*k,r=radius*k;
        auto d=[&](float x,float y) {
            const float qx=std::fabs(x-(x0+x1)*0.5f)-(x1-x0)*0.5f+r,qy=std::fabs(y-(y0+y1)*0.5f)-(y1-y0)*0.5f+r;
            return std::hypot(std::max(qx,0.f),std::max(qy,0.f))+std::min(std::max(qx,qy),0.f)-r;
        };
        if(rimFrom<1e8f)canvas.paint(left,top,right,bottom,[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)-1.2f*k)-0.8f*k)*clamp01((sy(y)-rimFrom)/rimLength);
        },[&](float,float,Rgb) {return rim;});
        canvas.paint(left,top,right,bottom,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
            return colour(x/k,sy(y));
        });
    };
    const float none=1e9f;
    const float foot=clieColumnFoot(profile,int(H));
    if(style==DeviceControlStyle::t415)
        panel(foot,12,Rgb{236,237,239},44,20,[](float x,float y) {return Rgb{22,22,24}+Rgb{3,3,3}*speckle(x,y);});
    else if(clieT615cBar(style))
        panel(foot,12,Rgb{240,241,243},34,20,[](float x,float y) {return t615cLip(x,std::max(y,0.f));});
    else if(style==DeviceControlStyle::n710c) {
        // The black surround under the face, as on the strip.
        panel(clieSurroundBottom(style),12,Rgb{240,241,243},52,20,[](float x,float y) {return Rgb{20,20,22}+Rgb{3,3,3}*speckle(x,y);});
        panel(foot,8,Rgb{},none,1,[](float x,float y) {return n710cFace(x,std::max(y,float(n710cFaceTop)+3));});
    }
    else if(style==DeviceControlStyle::sj22 || style==DeviceControlStyle::sl10 || style==DeviceControlStyle::sj33)
        panel(foot,8,Rgb{236,237,239},50,20,[](float x,float y) {return Rgb{22,22,24}+Rgb{3,3,3}*speckle(x,y);});
    else if(oval && !n6) {
        const ClieOvalLook& look=clieOvalLook(style);
        panel(foot,14,look.body*0.6f,clieS3xxPlateTop+clieS3xxPlateHeight*0.6f,8,[&](float x,float y) {
            return clieS3xxPlate(look,x,std::max(y,float(clieS3xxPlateTop)+3));
        });
    }
    // The bottom border's own edges where the strip draws them across its foot.
    if(style==DeviceControlStyle::th55) {
        const float x0=left,x1=right+40*k,y0=top-40*k,y1=stripTop+H*k,r=clieFootRadius*k;
        auto d=[&](float x,float y) {
            const float qx=std::fabs(x-(x0+x1)*0.5f)-(x1-x0)*0.5f+r,qy=std::fabs(y-(y0+y1)*0.5f)-(y1-y0)*0.5f+r;
            return std::hypot(std::max(qx,0.f),std::max(qy,0.f))+std::min(std::max(qx,qy),0.f)-r;
        };
        canvas.paint(left,top,right,bottom,[&](float x,float y) {
            return canvas.edge(std::fabs(d(x,y)+1.2f*k)-0.6f*k)*0.6f*clamp01((sy(y)-H+24)/12);
        },[](float,float,Rgb) {return Rgb{96,96,104};});
    }
    if(style==DeviceControlStyle::nx70v) {
        const float b1=stripTop+H*k;
        canvas.paint(left,b1-3*k,right,b1,[&](float,float y) {return canvas.edge(std::fabs(y-b1+1.2f*k)-0.7f*k)*0.6f;},
                     [](float,float,Rgb) {return Rgb{110,112,118};});
    }
    else if(deviceNxStyle(style)) {
        const float b1=stripTop+H*k;
        const Rgb foot=nxLook(style).foot;
        canvas.paint(left,b1-3*k,right,b1,[&](float,float y) {return canvas.edge(std::fabs(y-b1+1.2f*k)-0.7f*k)*0.6f;},
                     [&](float,float,Rgb) {return foot;});
    }
    if(profile.sideTabWidth>0) {
        paintClieJog(canvas,profile,0,pressed);
        for (size_t i = 0; i < profile.count; ++i) {
            const auto& b = profile.buttons[i];
            const bool held = bool(pressed & deviceKeyBit(b.key));
            if (b.key == keyIdHold) paintN710cHold(canvas,b.bounds,held);
            if (b.key == keyIdPower && b.section == DeviceControlSection::sideTab) {
                paintSilverKey(canvas,b.bounds,deviceButtonCorner(profile,b),held,b.icon,0.65f,clieJogLook,false);
                paintCompactKeySymbol(canvas,b.bounds,b.icon,held ? Rgb{190,100,35} : Rgb{62,62,68});
            }
        }
    }
    const float radius=deviceNxStyle(style) ? (H>=profile.height ? 18.f : 10.f) : clieFootRadius;
    paintRoundFoot(canvas,left,right,stripTop+H*k,radius*k,clieBackground,true,false);
}

void paintClieScreenEdge(Canvas& canvas, bool across, float at, float a, float b, float k) {
    canvas.clipLeft=-1e9f;canvas.clipRight=1e9f;
    auto depth=[&](float x,float y) {return across ? y-at : at-x;};
    const float x0=across ? a : at-1.5f*k,x1=across ? b : at,y0=across ? at : a,y1=across ? at+1.5f*k : b;
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(depth(x,y)-0.6f*k);},[](float,float,Rgb) {return Rgb{6,6,7};});
}

// Nokia Maemo tablets: the key column left of the LCD and the N810's and N900's keyboard tray.
// Each model's colours: the face round the LCD and its speckle, the column's key caps, the grooves
// round them and their ink; the tray, its keys, their outline and the two legend inks.
struct MaemoLook {
    Rgb face, cap, groove, ink, tray, key, keyEdge, legend, second;
    float speck;
};
const MaemoLook maemoLooks[]={
    // 770: charcoal face, silver keys.
    {Rgb{58,60,64},Rgb{200,202,207},Rgb{18,18,20},Rgb{52,54,60},Rgb{},Rgb{},Rgb{},Rgb{},Rgb{},2},
    // N800: silver face and keys.
    {Rgb{192,194,198},Rgb{206,208,212},Rgb{92,94,100},Rgb{66,68,74},Rgb{},Rgb{},Rgb{},Rgb{},Rgb{},1.5f},
    // N810: dark slate face with a lighter metal key strip; silver tray with white keys.
    {Rgb{50,56,66},Rgb{96,104,118},Rgb{16,18,22},Rgb{212,216,222},Rgb{194,196,200},Rgb{240,241,243},Rgb{126,128,134},
     Rgb{56,60,68},Rgb{34,116,158},1.5f},
    // N900: black tray and keys, white legends, light blue second legends.
    {Rgb{30,31,34},Rgb{},Rgb{},Rgb{},Rgb{32,33,35},Rgb{54,55,59},Rgb{8,8,9},Rgb{232,234,238},Rgb{96,190,226},1},
};
// maemoModel and maemoLooks index by style, so the four styles must stay consecutive.
static_assert(int(DeviceControlStyle::nokiaN900)-int(DeviceControlStyle::nokia770)==3);
int maemoModel(DeviceControlStyle style) {return int(style)-int(DeviceControlStyle::nokia770);}

// Signed distance to a rounded rectangle given by its edges; negative inside.
float maemoBox(float x, float y, float x0, float y0, float x1, float y1, float r) {
    const float qx=std::fabs(x-(x0+x1)*0.5f)-(x1-x0)*0.5f+r,qy=std::fabs(y-(y0+y1)*0.5f)-(y1-y0)*0.5f+r;
    return std::hypot(std::max(qx,0.f),std::max(qy,0.f))+std::min(std::max(qx,qy),0.f)-r;
}
float maemoBox(float x, float y, const SDL_Rect& r, float corner) {
    return maemoBox(x,y,float(r.x),float(r.y),float(r.x+r.w),float(r.y+r.h),corner);
}

enum class MaemoGlyph { back, menu, home, swap, menuLines, backspace, enter, shift, up, down, left, right, fn, space };
// Key and legend marks round their centre, about 16 units across; stroke centre lines, or negative
// inside the filled arrowheads.
float maemoGlyph(MaemoGlyph glyph, float x, float y) {
    float d=1e9f;
    auto line=[&](float ax,float ay,float bx,float by) {d=std::min(d,segment(x,y,ax,ay,bx,by));};
    auto head=[&](std::array<std::array<float,2>,3> p) {d=std::min(d,polygon(x,y,p));};
    switch(glyph) {
        case MaemoGlyph::back: return iconDistance(DeviceControlIcon::back,x,y);
        case MaemoGlyph::home: return iconDistance(DeviceControlIcon::home,x,y);
        case MaemoGlyph::menu:
            // A page of lines with a small arrowhead at its right side.
            d=std::fabs(box(x,y,-7,-7,2,7));
            line(-4.5f,-3.5f,-0.5f,-3.5f);line(-4.5f,0,-0.5f,0);line(-4.5f,3.5f,-0.5f,3.5f);
            head({{{4,0},{7.5f,-3},{7.5f,3}}});
            break;
        case MaemoGlyph::swap:
            // Two overlapping windows, the front one lower right.
            d=std::min(std::fabs(box(x,y,-2,-2,6,6)),std::max(std::fabs(box(x,y,-6,-6,2,2)),-box(x,y,-2,-2,6,6)));
            break;
        case MaemoGlyph::menuLines:
            line(-6,-4,6,-4);line(-6,0,4,0);line(-6,4,4,4);line(0,-7,0,-4);
            break;
        case MaemoGlyph::backspace:
            line(-7,0,7,0);line(-7,0,-3,-4);line(-7,0,-3,4);
            break;
        case MaemoGlyph::enter:
            line(6,-7,6,2);line(6,2,-6,2);line(-6,2,-2,-2);line(-6,2,-2,6);
            break;
        case MaemoGlyph::shift: {
            const std::array<std::array<float,2>,7> p{{{0,-7},{6.5f,-0.5f},{2.8f,-0.5f},{2.8f,6.5f},{-2.8f,6.5f},
                                                       {-2.8f,-0.5f},{-6.5f,-0.5f}}};
            d=std::fabs(polygon(x,y,p));
            break;
        }
        case MaemoGlyph::up: head({{{0,-4},{5,3.5f},{-5,3.5f}}});break;
        case MaemoGlyph::down: head({{{0,4},{5,-3.5f},{-5,-3.5f}}});break;
        case MaemoGlyph::left: head({{{-4,0},{3.5f,-5},{3.5f,5}}});break;
        case MaemoGlyph::right: head({{{4,0},{-3.5f,-5},{-3.5f,5}}});break;
        case MaemoGlyph::fn:
            // The N900's Fn key: an arrow pointing up and right.
            line(-5,5,5,-5);line(5,-5,-1,-5);line(5,-5,5,1);
            break;
        case MaemoGlyph::space:
            line(-13,3,13,3);line(-13,3,-13,0);line(13,3,13,0);
            break;
    }
    return d;
}
// A mark centred on (cx,cy), size units per glyph unit, strokes weight units either side.
void paintMaemoMark(Canvas& canvas, MaemoGlyph glyph, float cx, float cy, float size, float weight, Rgb ink) {
    const float R=16*size;
    canvas.paint(cx-R,cy-R,cx+R,cy+R,[&](float x,float y) {
        return canvas.edge(maemoGlyph(glyph,(x-cx)/size,(y-cy)/size)*size-weight);
    },[&](float,float,Rgb) {return ink;});
}
// Text from the stroke font, centred on cx with its cap height from top, size per font unit.
void paintMaemoText(Canvas& canvas, const char* text, float cx, float top, float size, Rgb ink) {
    const float hw=tg50TextWidth(text,size)*0.5f+2+2*size,weight=0.26f*size+0.15f;
    canvas.paint(cx-hw,top-2*size,cx+hw,top+8*size+1,[&](float x,float y) {
        return canvas.edge(tg50TextDistance(text,x-cx,y-top,size)-weight);
    },[&](float,float,Rgb) {return ink;});
}

// A raised key: a soft shadow under it, a dark outline, a face lit from above that rounds off at
// its edge and a fine highlight along its top. Held, it sinks and darkens. Returns the sink.
float paintMaemoKey(Canvas& canvas, float x0, float y0, float x1, float y1, float r, Rgb top, Rgb foot, Rgb edge,
                    bool held, float shadow=0.35f) {
    const float sink=held ? 0.8f : 0;
    auto d=[&](float x,float y) {return maemoBox(x,y,x0,y0,x1,y1,r);};
    canvas.paint(x0-3,y0-2,x1+3,y1+4,[&](float x,float y) {return clamp01((1.5f-d(x,y-1.6f))/3.5f)*shadow;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(x0-1,y0-1,x1+1,y1+1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float,float,Rgb) {return edge;});
    canvas.paint(x0,y0,x1,y1+1,[&](float x,float y) {return canvas.edge(d(x,y-sink)+0.9f);},[&](float x,float y,Rgb) {
        Rgb c=mix(top,foot,clamp01((y-y0-sink)/(y1-y0)));
        c=c*(1-0.14f*clamp01(1+(d(x,y-sink)+0.9f)/2.5f));
        return held ? c*0.78f : c;
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y-sink)+1.7f)-0.35f)*(held ? 0.1f : 0.5f)*
               clamp01((y0+(y1-y0)*0.45f-y)/((y1-y0)*0.45f));
    },[&](float,float,Rgb) {return top*1.1f+Rgb{16,16,16};});
    return sink;
}

// A five-way pad: a rounded square lit from above, then its centre key in a groove. kind 0 is the
// 770's convex silver pad with a chevron at each side, 1 the N800's raised rim round a dished face
// with a dash at each side, 2 the N810's bevelled metal ring round a light centre key. Held
// directions darken the quarter they own.
void paintMaemoPad(Canvas& canvas, const SDL_Rect& pad, float r, const SDL_Rect& sel, float sr, DeviceKeyMask pressed,
                   int kind, const MaemoLook& look) {
    const float x0=pad.x,y0=pad.y,x1=pad.x+pad.w,y1=pad.y+pad.h,cx=(x0+x1)*0.5f,cy=(y0+y1)*0.5f;
    auto d=[&](float x,float y) {return maemoBox(x,y,pad,r);};
    auto ds=[&](float x,float y) {return maemoBox(x,y,sel,sr);};
    const Rgb metal=kind==2 ? Rgb{170,172,178} : look.cap;
    canvas.paint(x0-4,y0-3,x1+4,y1+6,[&](float x,float y) {return clamp01((2-d(x,y-2.2f))/5)*0.45f;},
                 [](float,float,Rgb) {return Rgb{0,0,0};});
    canvas.paint(x0-3,y0-3,x1+3,y1+3,[&](float x,float y) {return canvas.edge(d(x,y)-1.3f);},
                 [&](float,float,Rgb) {return kind==1 ? look.groove : look.groove*0.8f;});
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(d(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01((y-y0)/pad.h),e=-d(x,y);
        Rgb c=mix(metal*1.08f,metal*0.84f,t);
        if(kind==1) {
            // A raised rim 11 units wide, its inner slope shaded, round a face dished towards the middle.
            const float inner=clamp01((e-11)*canvas.s);
            c=mix(c,mix(metal*0.9f,metal*1.04f,t),inner);
            c=c*(1-0.18f*canvas.edge(std::fabs(e-11)-0.6f));
        } else if(kind==2) {
            // A bevelled ring: lit on its outer slope at the top and its inner slope at the bottom.
            const float ring=clamp01(e/12);
            c=c*(1+0.16f*(1-ring)*(0.5f-t)+0.12f*ring*(t-0.5f));
            c=c+Rgb{10,10,10}*speckle(x*0.2f,y*3);
        } else {
            // Convex: brightest in the middle, rolling off to the edge.
            c=c*(1+0.08f*(1-std::hypot((x-cx)/(pad.w*0.5f),(y-cy-pad.h*0.15f)/(pad.h*0.5f))));
        }
        c=c*(1-0.22f*clamp01(1-e/3));
        const float inCentre=clamp01(1-(ds(x,y)-6)/4);
        return c*(1-0.3f*navigatorHeld(pad,x,y,pressed)*(1-inCentre));
    });
    // Highlight along the top edge.
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
        return canvas.edge(std::fabs(d(x,y)+1.1f)-0.4f)*0.6f*clamp01((cy-y)/(pad.h*0.5f))*(1-0.7f*navigatorHeld(pad,x,y,pressed));
    },[](float,float,Rgb) {return Rgb{250,251,253};});
    // Marks at the four sides.
    const Rgb mark=kind==1 ? look.ink*1.2f : look.ink;
    for(int i=0;i<4;++i) {
        const float ux=i==2 ? -1.f : i==3 ? 1.f : 0.f,uy=i==0 ? -1.f : i==1 ? 1.f : 0.f;
        const float reach=(ux!=0 ? pad.w : pad.h)*0.5f-(kind==0 ? 13.f : 6.f),mx=cx+ux*reach,my=cy+uy*reach;
        if(kind==0) {
            canvas.paint(mx-10,my-10,mx+10,my+10,[&](float x,float y) {
                const float px=x-mx,py=y-my,along=ux*px+uy*py,across=-uy*px+ux*py;
                return canvas.edge(segment(across,along,-7,-3,0,2.5f)-0.8f)+canvas.edge(segment(across,along,0,2.5f,7,-3)-0.8f);
            },[&](float,float,Rgb) {return mark;});
        } else if(kind==1) {
            canvas.paint(mx-10,my-10,mx+10,my+10,[&](float x,float y) {
                const float px=x-mx,py=y-my,along=ux*px+uy*py,across=-uy*px+ux*py;
                return canvas.edge(segment(across,along,-7,0,7,0)-0.7f)*0.8f;
            },[&](float,float,Rgb) {return mark;});
        }
    }
    // The centre key.
    const bool held=(pressed&deviceKeyBit(keyIdSelect))!=0;
    const float sink=held ? 0.8f : 0;
    canvas.paint(sel.x-3,sel.y-3,sel.x+sel.w+3,sel.y+sel.h+3,[&](float x,float y) {return canvas.edge(ds(x,y)-1.4f);},
                 [&](float,float,Rgb) {return look.groove;});
    const Rgb top=kind==2 ? Rgb{232,233,236} : kind==0 ? metal*0.86f : metal*1.06f;
    const Rgb foot=kind==2 ? Rgb{206,208,212} : kind==0 ? metal*0.7f : metal*0.86f;
    canvas.paint(sel.x,sel.y,sel.x+sel.w,sel.y+sel.h+1,[&](float x,float y) {return canvas.edge(ds(x,y-sink)+0.4f);},
                 [&](float x,float y,Rgb) {
        Rgb c=mix(top,foot,clamp01((y-sel.y-sink)/sel.h));
        // Domed: lighter in the middle, darker at the rim.
        const float rx=(x-sel.x-sel.w*0.5f)/(sel.w*0.5f),ry=(y-sel.y-sink-sel.h*0.4f)/(sel.h*0.5f);
        c=c*(1+0.1f*(0.5f-clamp01(rx*rx+ry*ry)));
        c=c*(1-0.18f*clamp01(1+ds(x,y-sink)/2.5f));
        return held ? c*0.75f : c;
    });
    canvas.paint(sel.x,sel.y,sel.x+sel.w,sel.y+sel.h,[&](float x,float y) {
        return canvas.edge(std::fabs(ds(x,y-sink)+1.2f)-0.35f)*(held ? 0.1f : 0.5f)*clamp01((sel.y+sel.h*0.5f-y)/(sel.h*0.5f));
    },[](float,float,Rgb) {return Rgb{252,253,255};});
    if(kind==0) {
        // A small dark dot in the middle of the 770's centre key.
        const float px=sel.x+sel.w*0.5f,py=sel.y+sel.h*0.5f+sink;
        canvas.paint(px-4,py-4,px+4,py+4,[&](float x,float y) {return canvas.edge(std::hypot(x-px,y-py)-2);},
                     [&](float,float,Rgb) {return look.groove;});
    }
}

const DeviceButton* maemoButton(const DeviceControlProfile& profile, KeyId key, DeviceControlSection section) {
    for(size_t i=0;i<profile.count;++i)
        if(profile.buttons[i].key==key && profile.buttons[i].section==section)return &profile.buttons[i];
    return nullptr;
}

// The column left of the LCD, in side tab units: x from -column width to 0, y from the window's
// top to 0 at the LCD's foot. The face runs from the window's left edge to the LCD with rounded
// outer corners; under the lower corner the tray shows while the N810's keyboard is out.
void paintMaemoColumn(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed, bool keyboardShown) {
    const int model=maemoModel(profile.style);
    const MaemoLook& look=maemoLooks[model];
    const float x0=-profile.sideTabWidth,x1=0,y0=-canvas.originY,y1=canvas.h/canvas.s-canvas.originY;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    const float radius=26;
    auto face=[&](float x,float y) {return maemoBox(x,y,x0,y0,x1+radius*2,y1,radius);};
    const bool tray=keyboardShown && profile.keyboardHeight>0;
    canvas.paint(x0,y0,x1,y1,[](float,float) {return 1.f;},[&](float,float y,Rgb) {
        return tray && y>y1-radius*2 ? look.tray*0.8f : palmBackdrop;
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(face(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(look.face*1.06f,look.face*0.94f,clamp01((y-y0)/(y1-y0)));
        if(model==2)c=c+Rgb{1,1,1}*(look.speck*2*speckle(x*0.04f,y*2));
        else c=c+Rgb{1,1,1}*look.speck*speckle(x,y);
        // Rolls away at the outer edge.
        return c*(1-0.35f*clamp01(1+face(x,y)/6));
    });
    canvas.paint(x0,y0,x1,y1,[&](float x,float y) {return canvas.edge(std::fabs(face(x,y)+2.2f)-0.5f)*0.35f;},
                 [&](float,float,Rgb) {return look.face*1.5f+Rgb{20,20,20};});
    constexpr auto tab=DeviceControlSection::sideTab;
    const auto* sel=maemoButton(profile,keyIdSelect,tab);
    const auto* up=maemoButton(profile,keyIdUp,tab);
    if(sel && up)paintMaemoPad(canvas,up->shape,up->corner,sel->bounds,sel->corner,pressed,model,look);
    const auto* back=maemoButton(profile,keyIdBack,tab);
    const auto* menu=maemoButton(profile,keyIdHard1,tab);
    const auto* home=maemoButton(profile,keyIdHome,tab);
    auto centre=[](const SDL_Rect& r) {return std::pair<float,float>{r.x+r.w*0.5f,r.y+r.h*0.5f};};
    if(model==0) {
        // Three separate silver keys.
        for(auto [b,glyph]:{std::pair<const DeviceButton*,MaemoGlyph>{back,MaemoGlyph::back},{menu,MaemoGlyph::menu},
                           {home,MaemoGlyph::home}}) {
            const auto& r=b->bounds;
            canvas.paint(r.x-3,r.y-3,r.x+r.w+3,r.y+r.h+3,[&](float x,float y) {return canvas.edge(maemoBox(x,y,r,b->corner)-1.4f);},
                         [&](float,float,Rgb) {return look.groove;});
            const float sink=paintMaemoKey(canvas,r.x,r.y,r.x+r.w,r.y+r.h,b->corner,look.cap*1.04f,look.cap*0.8f,
                                           look.groove,down(b->key),0);
            const auto [kx,ky]=centre(r);
            paintMaemoMark(canvas,glyph,kx,ky+sink,1.25f,1.05f,down(b->key) ? look.ink*0.8f : look.ink);
        }
    } else if(model==1) {
        // One rounded frame: Back its top, a raised Menu key across its middle, Home its foot.
        const SDL_Rect& g=back->shape;
        const float gx0=g.x,gy0=g.y,gx1=g.x+g.w,gy1=g.y+g.h,gr=back->corner;
        auto dg=[&](float x,float y) {return maemoBox(x,y,g,gr);};
        canvas.paint(gx0-4,gy0-3,gx1+4,gy1+6,[&](float x,float y) {return clamp01((2-dg(x,y-2.2f))/5)*0.4f;},
                     [](float,float,Rgb) {return Rgb{0,0,0};});
        canvas.paint(gx0-3,gy0-3,gx1+3,gy1+3,[&](float x,float y) {return canvas.edge(dg(x,y)-1.3f);},
                     [&](float,float,Rgb) {return look.groove;});
        const float split0=menu->bounds.y,split1=menu->bounds.y+menu->bounds.h;
        canvas.paint(gx0,gy0,gx1,gy1,[&](float x,float y) {return canvas.edge(dg(x,y));},[&](float x,float y,Rgb) {
            const float t=clamp01((y-gy0)/g.h),e=-dg(x,y);
            Rgb c=mix(look.cap*1.06f,look.cap*0.84f,t);
            c=c*(1-0.2f*clamp01(1-e/3));
            const bool held=(y<split0 && down(keyIdBack)) || (y>=split1 && down(keyIdHome));
            return held ? c*0.75f : c;
        });
        canvas.paint(gx0,gy0,gx1,gy1,[&](float x,float y) {
            return canvas.edge(std::fabs(dg(x,y)+1.1f)-0.4f)*0.6f*clamp01((split0-y)/(split0-gy0));
        },[](float,float,Rgb) {return Rgb{250,251,253};});
        const auto& m=menu->bounds;
        canvas.paint(m.x-3,m.y-3,m.x+m.w+3,m.y+m.h+3,[&](float x,float y) {return canvas.edge(maemoBox(x,y,m,menu->corner)-1.3f);},
                     [&](float,float,Rgb) {return look.groove;});
        const float sink=paintMaemoKey(canvas,m.x,m.y,m.x+m.w,m.y+m.h,menu->corner,look.cap*1.1f,look.cap*0.86f,
                                       look.groove,down(keyIdHard1),0.3f);
        const auto [mx,my]=centre(m);
        paintMaemoMark(canvas,MaemoGlyph::menu,mx,my+sink,1.1f,0.9f,look.ink);
        const float gcx=gx0+g.w*0.5f;
        paintMaemoMark(canvas,MaemoGlyph::back,gcx,(gy0+split0)*0.5f+(down(keyIdBack) ? 0.8f : 0),0.85f,0.85f,look.ink);
        paintMaemoMark(canvas,MaemoGlyph::home,gcx,(split1+gy1)*0.5f+(down(keyIdHome) ? 0.8f : 0),0.85f,0.85f,look.ink);
    } else if(model==2) {
        // A slim metal strip with rounded ends, split in the middle: task switcher over Back.
        const SDL_Rect& p=back->shape;
        const float px0=p.x,py0=p.y,px1=p.x+p.w,py1=p.y+p.h,pr=back->corner,mid=p.y+p.h*0.5f;
        auto dp=[&](float x,float y) {return maemoBox(x,y,p,pr);};
        canvas.paint(px0-3,py0-3,px1+3,py1+3,[&](float x,float y) {return canvas.edge(dp(x,y)-1.4f);},
                     [&](float,float,Rgb) {return look.groove;});
        canvas.paint(px0,py0,px1,py1,[&](float x,float y) {return canvas.edge(dp(x,y));},[&](float x,float y,Rgb) {
            // Brushed metal, rounded across its width.
            const float across=(x-(px0+px1)*0.5f)/(p.w*0.5f);
            Rgb c=look.cap*(1.08f-0.22f*across*across)+Rgb{6,6,6}*speckle(x*3,y*0.05f);
            c=c*(1-0.2f*clamp01(1+dp(x,y)/2.5f));
            const bool held=(y<mid && down(keyIdHome)) || (y>=mid && down(keyIdBack));
            return held ? c*0.72f : c;
        });
        canvas.paint(px0,mid-2,px1,mid+2,[&](float x,float y) {return canvas.edge(std::fabs(y-mid)-0.6f)*canvas.edge(dp(x,y));},
                     [&](float,float,Rgb) {return look.groove;});
        const float kcx=(px0+px1)*0.5f;
        paintMaemoMark(canvas,MaemoGlyph::swap,kcx,(py0+mid)*0.5f+(down(keyIdHome) ? 0.8f : 0),1.1f,0.9f,look.ink);
        paintMaemoMark(canvas,MaemoGlyph::back,kcx,(mid+py1)*0.5f+(down(keyIdBack) ? 0.8f : 0),0.9f,0.8f,look.ink);
    }
}

// Keyboard legends: the main legend (a letter low left, or a word or mark centred), a second one
// top right, both in the main ink unless blue is set.
struct MaemoLegend { const char* face; const char* second; MaemoGlyph mark; bool marked; };
constexpr MaemoLegend maemoLetter(const char* face, const char* second) {return {face,second,MaemoGlyph::back,false};}
constexpr MaemoLegend maemoMarked(MaemoGlyph mark) {return {"","",mark,true};}
const MaemoLegend n810Legends[n810KeyCount]={
    maemoLetter("Q","1"),maemoLetter("W","2"),maemoLetter("E","3"),maemoLetter("R","4"),maemoLetter("T","5"),
    maemoLetter("Y","6"),maemoLetter("U","7"),maemoLetter("I","8"),maemoLetter("O","9"),maemoLetter("P","0"),
    maemoMarked(MaemoGlyph::backspace),
    maemoLetter("A","!"),maemoLetter("S","\""),maemoLetter("D","@"),maemoLetter("F","#"),maemoLetter("G","\\"),
    maemoLetter("H","/"),maemoLetter("J","("),maemoLetter("K",")"),maemoLetter("L","*"),maemoLetter(",","?"),
    maemoMarked(MaemoGlyph::enter),
    maemoLetter("Z",""),maemoLetter("X","^"),maemoLetter("C","~"),maemoLetter("V","%"),maemoLetter("B","&"),
    maemoLetter("N","$"),maemoLetter("M",""),maemoLetter(";",":"),maemoLetter("-","_"),maemoLetter("+","="),
    maemoLetter("Fn",""),maemoMarked(MaemoGlyph::shift),maemoLetter("Chr",""),maemoLetter("",""),
    maemoLetter(",","<"),maemoLetter(".",">"),maemoLetter("Ctrl",""),maemoMarked(MaemoGlyph::shift),
};
const MaemoLegend n900Legends[n900KeyCount]={
    maemoLetter("Ctrl","Sym"),maemoLetter("Q","1"),maemoLetter("W","2"),maemoLetter("E","3"),maemoLetter("R","4"),
    maemoLetter("T","5"),maemoLetter("Y","6"),maemoLetter("U","7"),maemoLetter("I","8"),maemoLetter("O","9"),
    maemoLetter("P","0"),maemoLetter(",","?"),maemoMarked(MaemoGlyph::backspace),
    maemoMarked(MaemoGlyph::fn),maemoLetter("A","*"),maemoLetter("S","+"),maemoLetter("D","#"),maemoLetter("F","-"),
    maemoLetter("G","_"),maemoLetter("H","("),maemoLetter("J",")"),maemoLetter("K",";"),maemoLetter("L",":"),
    maemoLetter(".","!"),maemoMarked(MaemoGlyph::up),maemoMarked(MaemoGlyph::enter),
    maemoMarked(MaemoGlyph::shift),maemoLetter("Z",""),maemoLetter("X","$"),maemoLetter("C","="),maemoLetter("V","/"),
    maemoLetter("B","\\"),maemoLetter("N","\""),maemoLetter("M","'"),maemoLetter("","@"),
    maemoMarked(MaemoGlyph::left),maemoMarked(MaemoGlyph::down),maemoMarked(MaemoGlyph::right),
};

// One keyboard key with its legends; the N900's sit on black caps in white and light blue, the
// N810's on white caps in dark grey and blue.
void paintMaemoKeyboardKey(Canvas& canvas, const DeviceButton& b, const MaemoLegend& legend, bool held, bool n900,
                           const MaemoLook& look) {
    const auto& r=b.bounds;
    const float x0=r.x,y0=r.y,x1=r.x+r.w,y1=r.y+r.h;
    const Rgb top=n900 ? look.key*1.1f : look.key,foot=n900 ? look.key*0.78f : look.key*0.9f;
    const float sink=paintMaemoKey(canvas,x0,y0,x1,y1,b.corner,top,foot,look.keyEdge,held,n900 ? 0.5f : 0.3f);
    const Rgb ink=held ? look.legend*(n900 ? 0.8f : 1.2f) : look.legend,blue=look.second;
    const float cx=(x0+x1)*0.5f,cy=(y0+y1)*0.5f+sink;
    const float big=n900 ? 2.f : 2.2f,small=n900 ? 1.3f : 1.45f;
    if(legend.marked) {
        const bool arrow=legend.mark==MaemoGlyph::up || legend.mark==MaemoGlyph::down || legend.mark==MaemoGlyph::left ||
                         legend.mark==MaemoGlyph::right;
        paintMaemoMark(canvas,legend.mark,cx,cy,arrow ? 1.f : 1.2f,arrow ? 0.2f : 0.85f,legend.mark==MaemoGlyph::fn ? blue : ink);
    } else if(std::strlen(legend.face)>1) {
        if(*legend.second) {
            // The N900's Sym over Ctrl.
            paintMaemoText(canvas,legend.second,cx,cy-9.5f,1.25f,ink);
            paintMaemoText(canvas,legend.face,cx,cy+1.5f,1.25f,ink);
        } else paintMaemoText(canvas,legend.face,cx,cy-4.8f,1.6f,ink);
    } else {
        if(*legend.face) {
            const float w=tg50TextWidth(legend.face,big);
            const float lx=n900 ? cx-4 : x0+8+w*0.5f,baseline=y1-(n900 ? 9.f : 8.f)+sink;
            paintMaemoText(canvas,legend.face,lx,baseline-6*big,big,ink);
        }
        if(*legend.second) {
            const float w=tg50TextWidth(legend.second,small);
            paintMaemoText(canvas,legend.second,x1-6-w*0.5f,y0+(n900 ? 4.f : 5.f)+sink,small,
                           n900 || std::isalnum(static_cast<unsigned char>(*legend.face)) ? blue : ink);
        }
    }
    if(n900 && b.key==maemoKey(34))paintMaemoMark(canvas,MaemoGlyph::space,cx-4,cy+5,1,0.8f,ink);
}

// The N810's and N900's keyboard tray under the LCD, in strip units across the column and LCD: a
// shadow along the slider's foot at the top, rounded lower corners, the N810's five-way and Menu
// key left of its white keys, the N900's black keys in a shallow well.
void paintMaemoKeyboard(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed) {
    const int model=maemoModel(profile.style);
    const MaemoLook& look=maemoLooks[model];
    const bool n900=model==3;
    const float W=profile.width,H=profile.height,radius=n900 ? 30.f : 24.f;
    auto down=[&](KeyId key) {return (pressed&deviceKeyBit(key))!=0;};
    auto tray=[&](float x,float y) {return maemoBox(x,y,0,-2*radius,W,H,radius);};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return palmBackdrop;});
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(tray(x,y));},[&](float x,float y,Rgb) {
        Rgb c=mix(look.tray*1.04f,look.tray*0.92f,clamp01(y/H));
        c=c+Rgb{1,1,1}*(n900 ? look.speck*speckle(x,y) : 3*speckle(x*0.03f,y*2));
        return c*(1-0.4f*clamp01(1+tray(x,y)/7));
    });
    canvas.paint(0,H*0.5f,W,H,[&](float x,float y) {return canvas.edge(std::fabs(tray(x,y)+2.4f)-0.5f)*0.4f;},
                 [&](float,float,Rgb) {return look.tray*1.25f+Rgb{18,18,18};});
    // The slider's shadow along the top.
    canvas.paint(0,0,W,10,[&](float,float y) {return 0.55f*clamp01(1-y/(n900 ? 9.f : 7.f));},
                 [](float,float,Rgb) {return Rgb{6,6,8};});
    constexpr auto kb=DeviceControlSection::keyboard;
    if(n900) {
        // The keys' well, a little darker, with a lit lower lip.
        const auto& first=profile.buttons[0].bounds;const auto& last=profile.buttons[n900KeyCount-1].bounds;
        const float wx0=first.x-9,wy0=first.y-9,wx1=last.x+last.w+9,wy1=last.y+last.h+9;
        auto dw=[&](float x,float y) {return maemoBox(x,y,wx0,wy0,wx1,wy1,14);};
        canvas.paint(wx0-2,wy0-2,wx1+2,wy1+2,[&](float x,float y) {return canvas.edge(dw(x,y));},[&](float,float y,Rgb) {
            return mix(look.tray*0.55f,look.tray*0.75f,clamp01((y-wy0)/(wy1-wy0)));
        });
        canvas.paint(wx0-2,wy0-2,wx1+2,wy1+2,[&](float x,float y) {
            return canvas.edge(std::fabs(dw(x,y)-0.8f)-0.5f)*0.5f*clamp01((y-wy0)/(wy1-wy0));
        },[](float,float,Rgb) {return Rgb{92,94,100};});
    } else {
        const auto* sel=maemoButton(profile,keyIdSelect,kb);
        const auto* up=maemoButton(profile,keyIdUp,kb);
        if(sel && up)paintMaemoPad(canvas,up->shape,up->corner,sel->bounds,sel->corner,pressed,2,look);
        if(const auto* menu=maemoButton(profile,keyIdHard1,kb)) {
            const auto& m=menu->bounds;
            canvas.paint(m.x-3,m.y-3,m.x+m.w+3,m.y+m.h+3,[&](float x,float y) {return canvas.edge(maemoBox(x,y,m,menu->corner)-1.6f);},
                         [&](float,float,Rgb) {return look.tray*0.62f;});
            const float sink=paintMaemoKey(canvas,m.x,m.y,m.x+m.w,m.y+m.h,menu->corner,look.key,look.key*0.88f,look.keyEdge,
                                           down(keyIdHard1),0.3f);
            paintMaemoMark(canvas,MaemoGlyph::menuLines,m.x+m.w*0.5f,m.y+m.h*0.5f+sink,1.05f,0.75f,look.legend);
        }
    }
    const MaemoLegend* legends=n900 ? n900Legends : n810Legends;
    const int keys=n900 ? n900KeyCount : n810KeyCount;
    for(int i=0;i<keys;++i) {
        const auto& b=profile.buttons[i];
        paintMaemoKeyboardKey(canvas,b,legends[i],down(b.key),n900,look);
    }
}

void drawDeviceLamp(SDL_Renderer* renderer, int x, int y, uint8_t colour) {
    constexpr int size = 16;
    Canvas canvas(size, size, 1);
    Uint8 red = 0, green = 0, blue = 0, alpha = 0;
    SDL_GetRenderDrawColor(renderer, &red, &green, &blue, &alpha);
    std::fill(canvas.pixels.begin(), canvas.pixels.end(), Rgb{float(red), float(green), float(blue)});
    paintLedLamp(canvas, size / 2, size / 2, colour, 1);
    if (auto* texture = canvasTexture(renderer, canvas)) {
        const SDL_Rect dest{x, y, size, size};
        SDL_RenderCopy(renderer, texture, nullptr, &dest);
        SDL_DestroyTexture(texture);
    }
}

void paintCollieControls(Canvas& canvas, const DeviceControlProfile& profile, DeviceKeyMask pressed,
                         const DeviceControlView& view) {
    const int height = deviceControlsUnits(profile, view);
    const int coverTop = view.keyboard ? profile.keyboardHeight : 0;
    canvas.paint(0,0,profile.width,height,[](float,float) {return 1.f;},[&](float,float y,Rgb) {
        return y < coverTop ? Rgb{51,58,70}
                            : mix(Rgb{228,229,231},Rgb{164,171,180},(y-coverTop)/72.f);
    });
    for (size_t i=0;i<profile.count;++i) {
        const auto& button = profile.buttons[i];
        const bool typing = button.section == DeviceControlSection::keyboard;
        if (typing && !view.keyboard) continue;
        auto r = button.bounds;
        r.y = deviceShownRow(profile,view,r.y);
        const bool held = bool(pressed & deviceKeyBit(button.key));
        paintSilverKey(canvas,r,button.corner,held,button.icon,0.65f,deKeyLook,!typing);
        if (typing)
            paintZaurusText(canvas,button.label,r.x+r.w/2.f,r.y+5+(held ? 1 : 0),0.78f,Rgb{34,43,60});
    }
}

static void paintTosaControls(Canvas& canvas, const DeviceControlProfile& profile,
                              DeviceKeyMask pressed, const DeviceControlView& view) {
    const auto height = deviceControlsUnits(profile, view);
    const Rgb silver{177, 184, 192}, front{213, 220, 226}, graphite{50, 57, 66};
    const SilverKeyLook cap{graphite, Rgb{105, 115, 129}, Rgb{65, 73, 84}, Rgb{32, 38, 46},
                            silver, Rgb{250, 251, 252}, Rgb{254, 254, 254}, 1.2f, 0.8f, 0.1f};
    const SDL_Rect plate{0, -8, profile.width, height + 8};
    canvas.paint(0, 0, profile.width, height,
                 [&](float x, float y) { return canvas.edge(deviceRoundedDistance(plate, 20, x, y)); },
                 [&](float, float y, Rgb) { return mix(front, silver, clamp01(y / height)); });
    if (view.keyboard) {
        canvas.paint(7, 99, profile.width - 7, height - 5, [](float, float) { return 0.22f; },
                     [&](float, float, Rgb) { return graphite; });
    }
    for (size_t i = 0; i < profile.count; ++i) {
        const auto& button = profile.buttons[i];
        if (!deviceControlShown(button, view)) continue;
        const auto rect = button.bounds;
        const bool held = bool(pressed & deviceKeyBit(button.key));
        paintSilverKey(canvas, rect, deviceButtonCorner(profile, button), held, button.icon, 1, cap, false);
        if (button.icon == DeviceControlIcon::legend)
            paintZaurusText(canvas, button.label, rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f - 3.5f,
                            rect.w > 64 ? 1.2f : 1.0f, held ? cap.inkHeld : cap.ink);
    }
}

void drawDeviceControls(SDL_Renderer* renderer, const DeviceControlProfile& profile,
                        int width, int height, float scale, DeviceKeyMask pressed,
                        const DeviceControlView& shown, DeviceStick stick, bool stickOnly) {
    const auto view=deviceCaseUpright(shown);
    const auto origin=deviceStripOrigin(width,height,shown);
    if(shown.caseTurns) {
        // Drawn upright with the directions held as the case has them, then turned at the end.
        const DeviceKeyMask held=pressed;
        for(KeyId key:{keyIdUp,keyIdDown,keyIdLeft,keyIdRight}) {
            const KeyId now=deviceCaseKey(key,shown.caseTurns);
            pressed&=~deviceKeyBit(key);
            if(held&deviceKeyBit(now))pressed|=deviceKeyBit(key);
        }
        width=profile.width/profile.unit;
        height=origin.y;
    }
    if(!profile.count || !deviceControlsUnits(profile,view))return;
    // The canvas is in strip units, scale/unit device pixels each; the side tab widens it.
    const int u=profile.unit;
    const DeviceControlTransform transform(profile,width,view);
    // Beside a CLIE's jog column the strip is drawn at its scale right of the column, from
    // screenHeight+top; the column's canvas carries on down beside it.
    const bool beside=deviceSideTabBesideButtons(profile,view) || deviceJogColumnBesideScreen(profile,view);
    // Strips with a side tab (spanning the tab's column and the screen when it's beside the
    // screen), the Zodiac's and any strip with its side tab left of the keyboard scale to the
    // window; the canvas stays in strip units.
    const bool scaled=(deviceControlsSpanWindow(profile) && !beside) || deviceControlsFitWidth(profile) ||
                      deviceSideTabBelowScreen(profile,view);
    Canvas canvas(scaled || beside ? profile.width : deviceControlsWidth(profile,width,view)*u,
                  deviceControlsUnits(profile,view),scale*transform.scale);
    // Allocate the same integer device rectangle as the cached renderer target.
    if(scaled) {
        canvas.w=int(deviceControlsWidth(profile,width,view)*scale);
        canvas.h=int(deviceControlsHeight(profile,width,view)*scale);
        canvas.pixels.resize(size_t(canvas.w)*canvas.h);
    }
    const int stripX=beside ? int(std::lround(transform.left*scale)) : 0;
    if(beside) {
        canvas.w=int(deviceControlsWidth(profile,width,view)*scale)-stripX;
        canvas.h=int((deviceControlsHeight(profile,width,view)-transform.top)*scale);
        canvas.pixels.resize(size_t(canvas.w)*canvas.h);
    }
    canvas.originX=scaled ? transform.left/transform.scale : beside ? 0 : deviceScreenLeft(profile,view)*u;
    switch(profile.style) {
        case DeviceControlStyle::tosa: paintTosaControls(canvas, profile, pressed, view); break;
        case DeviceControlStyle::e2: paintE2Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::zire72: paintZire72Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::m515: paintM515Controls(canvas,profile,width*u,pressed,m515Look);break;
        case DeviceControlStyle::iiix: paintIIIxControls(canvas,profile,width*u,pressed,iiixLook);break;
        case DeviceControlStyle::iiie: paintIIIxControls(canvas,profile,width*u,pressed,iiieLook);break;
        case DeviceControlStyle::iiixe: paintIIIxControls(canvas,profile,width*u,pressed,iiixeLook);break;
        case DeviceControlStyle::iii: paintIIIxControls(canvas,profile,width*u,pressed,palmIIILook);break;
        case DeviceControlStyle::m125: paintM125Controls(canvas,profile,width*u,pressed,m125Look);break;
        case DeviceControlStyle::m100: paintM125Controls(canvas,profile,width*u,pressed,m100Look);break;
        case DeviceControlStyle::m105: paintM125Controls(canvas,profile,width*u,pressed,m105Look);break;
        case DeviceControlStyle::v: paintVControls(canvas,profile,width*u,pressed,vLook);break;
        case DeviceControlStyle::vx: paintVControls(canvas,profile,width*u,pressed,vxLook);break;
        case DeviceControlStyle::m500: paintM515Controls(canvas,profile,width*u,pressed,m500Look);break;
        case DeviceControlStyle::c500: paintM515Controls(canvas,profile,width*u,pressed,c500Look);break;
        case DeviceControlStyle::m505: paintM515Controls(canvas,profile,width*u,pressed,m505Look);break;
        case DeviceControlStyle::m520: paintM515Controls(canvas,profile,width*u,pressed,m520Look);break;
        case DeviceControlStyle::m130: paintM125Controls(canvas,profile,width*u,pressed,m130Look);break;
        case DeviceControlStyle::iiic: paintIIIcControls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::tg50: paintTg50Controls(canvas,profile,profile.width,pressed,view,transform);break;
        case DeviceControlStyle::zodiac:
            if(stickOnly && !zodiacStickWindow(canvas,profile,DeviceControlSection::below,0,float(profile.width),0))return;
            paintZodiacControls(canvas,profile,pressed,stick,DeviceControlSection::below,0,float(profile.width),profile.height);
            break;
        case DeviceControlStyle::ipaq210: paintIpaq210Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::deviceEmulator:
        case DeviceControlStyle::deviceEmulatorSmartphone: paintDeviceEmulatorControls(canvas,profile,pressed,view);break;
        case DeviceControlStyle::rx1950: paintRx1950Controls(canvas,profile,width*u,pressed,stick);break;
        case DeviceControlStyle::h4350: paintH4350Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::treo650: paintTreo650Controls(canvas,profile,width*u,pressed,view,treo650Look,stick.keyboardLit);break;
        case DeviceControlStyle::hp360lx: paintHp360lxControls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::treo650Sprint:
            paintTreo650Controls(canvas,profile,width*u,pressed,view,treo650SprintLook,stick.keyboardLit);
            break;
        case DeviceControlStyle::zire31: paintZire31Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::palmZ22: paintPalmZ22Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::pilot:
        case DeviceControlStyle::pilotPersonal:
        case DeviceControlStyle::pilotEarly: paintPilotControls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::t415:
        case DeviceControlStyle::t600c:
        case DeviceControlStyle::t625c:
        case DeviceControlStyle::t650c:
        case DeviceControlStyle::t675c:
        case DeviceControlStyle::t615c: paintT415Controls(canvas,profile,beside || scaled ? profile.width : width*u,pressed,beside);break;
        case DeviceControlStyle::n710c: paintN710cControls(canvas,profile,beside || scaled ? profile.width : width*u,pressed,beside);break;
        case DeviceControlStyle::clieS300:
        case DeviceControlStyle::clieS320:
        case DeviceControlStyle::clieS360:
        case DeviceControlStyle::n610c:
            paintClieOvalControls(canvas,profile,beside || scaled ? profile.width : width*u,pressed,beside);
            break;
        case DeviceControlStyle::sj22:
        case DeviceControlStyle::sl10: paintSj22Controls(canvas,profile,beside || scaled ? profile.width : width*u,pressed,beside);break;
        case DeviceControlStyle::palmVII: paintIIIxControls(canvas,profile,width*u,pressed,palmVIILook);break;
        case DeviceControlStyle::trgPro: paintIIIxControls(canvas,profile,width*u,pressed,trgProLook);break;
        case DeviceControlStyle::i705: paintM515Controls(canvas,profile,width*u,pressed,i705Look);break;
        case DeviceControlStyle::sj33:
            paintUpstreamBControls(canvas,profile,beside || scaled ? profile.width : width*u,pressed,stick);break;
        case DeviceControlStyle::handera330:
        case DeviceControlStyle::legendP168:
        case DeviceControlStyle::nr70:
        case DeviceControlStyle::tungstenW: paintUpstreamBControls(canvas,profile,width*u,pressed,stick);break;
        case DeviceControlStyle::acerS11: paintAcerS11Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::nx70v: paintNx70vControls(canvas,profile,pressed,view,transform);break;
        case DeviceControlStyle::nx73v:
        case DeviceControlStyle::nx80v:
        case DeviceControlStyle::nz90: paintNxControls(canvas,profile,pressed,view,transform);break;
        case DeviceControlStyle::ux50:
        case DeviceControlStyle::ux40: paintUxControls(canvas,profile,pressed,view);break;
        case DeviceControlStyle::th55: paintTh55Controls(canvas,profile,beside || scaled ? profile.width : width*u,pressed,beside);break;
        case DeviceControlStyle::vz90: paintVz90Controls(canvas,profile,pressed,stick.dial);break;
        case DeviceControlStyle::visorGraphite:
        case DeviceControlStyle::visorIce:
        case DeviceControlStyle::visorBlue:
        case DeviceControlStyle::visorOrange:
        case DeviceControlStyle::visorGreen:
        case DeviceControlStyle::visorPlatinum:
        case DeviceControlStyle::visorPrism:
        case DeviceControlStyle::visorNeoBlue:
        case DeviceControlStyle::visorNeoSmoke:
        case DeviceControlStyle::visorNeoRed:
        case DeviceControlStyle::visorPro: paintVisorControls(canvas,profile,width*u,pressed,visorLook(profile.style));break;
        case DeviceControlStyle::visorEdgeSilver:
        case DeviceControlStyle::visorEdgeBlue:
        case DeviceControlStyle::visorEdgeRed: paintVisorEdgeControls(canvas,profile,width*u,pressed,visorEdgeLook(profile.style));break;
        case DeviceControlStyle::treoSilver:
        case DeviceControlStyle::treoBlueSilver:
        case DeviceControlStyle::treoSlate:
        case DeviceControlStyle::treoLightSilver:
            paintTreoControls(canvas,profile,width*u,pressed,view,treoLook(profile.style),stick.keyboardLit);
            break;
        case DeviceControlStyle::tungstenT:
        case DeviceControlStyle::tungstenT2:
            paintTungstenTControls(canvas,profile,width*u,pressed,
                                   tungstenTLooks[profile.style==DeviceControlStyle::tungstenT2 ? 1 : 0]);
            break;
        case DeviceControlStyle::rx5915: paintRx5915Controls(canvas,profile,width*u,pressed,stick.lampShown ? stick.lamp&3 : 0);break;
        case DeviceControlStyle::aximX51v: paintAximX51vControls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::ipaqH3600: paintIpaqH3600Controls(canvas,profile,width*u,pressed,ipaqH3600Look);break;
        case DeviceControlStyle::ipaqH3700: paintIpaqH3600Controls(canvas,profile,width*u,pressed,ipaqH3700Look);break;
        case DeviceControlStyle::ipaqH3800: paintIpaqH3800Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::a300: paintA300Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::jornada545: paintJornada540Controls(canvas,profile,width*u,pressed,jornada545Look);break;
        case DeviceControlStyle::jornada548: paintJornada540Controls(canvas,profile,width*u,pressed,jornada548Look);break;
        case DeviceControlStyle::collie: paintCollieControls(canvas,profile,pressed,view);break;
        case DeviceControlStyle::jornada720:
            paintJornada720Controls(canvas,profile,width*u,pressed,view,jornada720Look);
            break;
        case DeviceControlStyle::jornada728:
            paintJornada720Controls(canvas,profile,width*u,pressed,view,jornada728Look);
            break;
        case DeviceControlStyle::jornada820:
            paintJornada820Controls(canvas,profile,width*u,pressed,view);
            break;
        case DeviceControlStyle::mobilePro900:
        case DeviceControlStyle::mobilePro750:
        case DeviceControlStyle::mobilePro700:
        case DeviceControlStyle::mobilePro790: paintMobilePro900Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::mobilePro880: paintMobilePro880Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::casioE55: paintCasioPalmControls(canvas,profile,width*u,pressed,casioE55Look);break;
        case DeviceControlStyle::casioEm500: paintCasioPalmControls(canvas,profile,width*u,pressed,casioEm500Look);break;
        case DeviceControlStyle::casioE700: paintCasioPalmControls(canvas,profile,width*u,pressed,casioE700Look);break;
        case DeviceControlStyle::casioBe300: paintCasioBe300Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::philipsNino: paintPhilipsNinoControls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::magicLink: paintMagicCapControls(canvas,profile,width*u,pressed,magicLinkLook);break;
        case DeviceControlStyle::envoy: paintMagicCapControls(canvas,profile,width*u,pressed,envoyLook);break;
        case DeviceControlStyle::p900:
        case DeviceControlStyle::p800:
        case DeviceControlStyle::p910:
            paintP900Controls(canvas,profile,beside || scaled ? profile.width : width*u,pressed,p900LookFor(profile.style));
            break;
        case DeviceControlStyle::p910Open:
            paintP910Keyboard(canvas,profile,beside || scaled ? profile.width : width*u,pressed);
            break;
        case DeviceControlStyle::newtonOmp: paintNewtonSilkControls(canvas,profile,width*u,pressed,newtonOmpLook);break;
        case DeviceControlStyle::newtonPi7000: paintNewtonSilkControls(canvas,profile,width*u,pressed,newtonPi7000Look);break;
        case DeviceControlStyle::newtonNotePhone: paintNewtonSilkControls(canvas,profile,width*u,pressed,newtonNotePhoneLook);break;
        case DeviceControlStyle::newtonLindy: paintNewtonSilkControls(canvas,profile,width*u,pressed,newtonLindyLook);break;
        case DeviceControlStyle::newtonMarco: paintNewtonSilkControls(canvas,profile,width*u,pressed,newtonMarcoLook);break;
        case DeviceControlStyle::newtonMp2x00: break;
        case DeviceControlStyle::emate300: paintEmate300Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::workPadZ50: paintWorkPadZ50Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::casioA11:
        case DeviceControlStyle::casioA51: paintCasioA11Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::mobilePro450: paintMobilePro450Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::velo1: paintVelo1Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::nokia770:
        case DeviceControlStyle::nokiaN800:
        case DeviceControlStyle::nokiaN810:
        case DeviceControlStyle::nokiaN900: paintMaemoKeyboard(canvas,profile,pressed);break;
        case DeviceControlStyle::tungstenE: paintTungstenEControls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::zire21: paintZire21Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::zire71: paintZire71Controls(canvas,profile,width*u,pressed,view);break;
        case DeviceControlStyle::treo600: paintTreo650Controls(canvas,profile,width*u,pressed,view,treo600Look,stick.keyboardLit);break;
        case DeviceControlStyle::tungstenC: paintTungstenCControls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::tungstenT3: paintTungstenT3Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::tungstenT5: paintTungstenT5Controls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::lifeDrive: paintLifeDriveControls(canvas,profile,width*u,pressed);break;
        case DeviceControlStyle::treo680: paintTreo650Controls(canvas,profile,width*u,pressed,view,treo680Look,stick.keyboardLit);break;
        case DeviceControlStyle::treo700p:
            paintTreo650Controls(canvas,profile,width*u,pressed,view,treo700pLook,stick.keyboardLit);
            break;
        case DeviceControlStyle::treo755p:
            paintTreo650Controls(canvas,profile,width*u,pressed,view,treo755pLook,stick.keyboardLit);
            break;
        case DeviceControlStyle::centro: paintCentroControls(canvas,profile,width*u,pressed,view,stick.keyboardLit);break;
        case DeviceControlStyle::tj25:
        case DeviceControlStyle::tj27:
        case DeviceControlStyle::tj37: paintClieTjControls(canvas,profile,width*u,pressed);break;
        default:
            if(communicatorArt(profile.style))paintCommunicatorControls(canvas,profile,pressed);
            else paintTxControls(canvas,profile,width*u,pressed);
    }
    if (stick.lampShown) {
        switch (profile.style) {
            case DeviceControlStyle::h4350:
                paintLedLamp(canvas, (width * u - profile.width) / 2.f + 30, 12, stick.lamp & 4, 1);
                paintLedLamp(canvas, (width * u + profile.width) / 2.f - 30, 12, stick.lamp & 3, 1);
                break;
            // The wireless light, between the power and rotate keys. HP's manual gives its blue.
            case DeviceControlStyle::rx5915:
                paintLedLamp(canvas, (width * u - profile.width) / 2.f + 122, rx5915EndTop + 7, stick.lamp & 4, 0.9f);
                break;
            case DeviceControlStyle::m500:
            case DeviceControlStyle::m505:
            case DeviceControlStyle::m515:
            case DeviceControlStyle::m520:
            case DeviceControlStyle::c500:
                paintLedLamp(canvas, width * u / 2.f + 29, 12, stick.lamp, 1);
                break;
            case DeviceControlStyle::treo650:
            case DeviceControlStyle::treo650Sprint:
                paintLedLamp(canvas, width * u - 26, 12, stick.lamp, 1);
                break;
            case DeviceControlStyle::t415:
            case DeviceControlStyle::t600c:
            case DeviceControlStyle::t625c:
            case DeviceControlStyle::t615c:
                paintLedLamp(canvas, (beside || scaled ? profile.width : width * u) - 16.f, 24, stick.lamp, 1);
                break;
            case DeviceControlStyle::ux50:
            case DeviceControlStyle::ux40:
                paintLedLamp(canvas, profile.width - 34.f, deviceControlsUnits(profile, view) - 23.f, stick.lamp, 1);
                break;
            case DeviceControlStyle::th55:
                paintLedLamp(canvas, profile.width - 17.f, 11, stick.lamp, 0.8f);
                break;
            case DeviceControlStyle::vz90:
                paintLedLamp(canvas, profile.width - 29.f, 32, stick.lamp, 1);
                break;
            default: break;
        }
    }
    for(int turn=0;turn<shown.caseTurns;++turn) {
        std::vector<Rgb> turned(canvas.pixels.size());
        for(int y=0;y<canvas.h;++y)for(int x=0;x<canvas.w;++x)
            turned[size_t(canvas.w-1-x)*canvas.h+y]=canvas.pixels[size_t(y)*canvas.w+x];
        canvas.pixels.swap(turned);
        std::swap(canvas.w,canvas.h);
    }
    if(auto* texture=canvasTexture(renderer,canvas)) {
        const SDL_Rect dest{stripX+int(std::lround(origin.x*scale))+canvas.left,
                            int(std::lround((height+transform.top)*scale))+canvas.top,canvas.w,canvas.h};
        SDL_RenderCopy(renderer,texture,nullptr,&dest);
        SDL_DestroyTexture(texture);
    }
    if(!deviceSideTabBelowScreen(profile,view))return;
    // The side tab left of the keyboard, on its own canvas in side tab units.
    const int tabWidth=int(transform.left);
    Canvas tab(tabWidth*u,0,scale/u);
    tab.w=int(tabWidth*scale);tab.h=canvas.h;
    tab.pixels.resize(size_t(tab.w)*tab.h);
    tab.originX=tabWidth*u;
    tab.originY=transform.sidebarTop*u;
    if(profile.style==DeviceControlStyle::nx70v)paintNx70vControls(tab,profile,pressed,view,transform,true);
    else if(deviceNxStyle(profile.style))paintNxControls(tab,profile,pressed,view,transform,true);
    else if(p900Style(profile.style))paintP900Column(tab,profile,pressed);
    else paintTg50Controls(tab,profile,profile.width,pressed,view,transform,true);
    if(auto* texture=canvasTexture(renderer,tab)) {
        const SDL_Rect dest{0,int(std::lround(height*scale)),tab.w,tab.h};
        SDL_RenderCopy(renderer,texture,nullptr,&dest);
        SDL_DestroyTexture(texture);
    }
}

static void paintMessagePadEdge(Canvas& canvas, const DeviceControlProfile& profile) {
    const SDL_Rect r{-34,-448,28,56};
    const float right = profile.sideTab.x + profile.sideTab.w;
    canvas.paint(profile.sideTab.x,profile.sideTab.y,right,profile.sideTab.y+profile.sideTab.h,
                 [](float,float) {return 1.f;},
                 [&](float x,float y,Rgb) {
                     const float highlight = std::clamp((right-x)/profile.sideTab.w,0.f,1.f);
                     return Rgb{32,35,38} + Rgb{15,15,16}*highlight +
                            Rgb{2,2,2}*speckle(x,y);
                 });
    const float x = r.x + r.w*0.5f;
    const float y = r.y + r.h*0.5f;
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,
                 [&](float px,float py) {return canvas.edge(deviceRoundedDistance(r,5,px,py));},
                 [](float,float,Rgb) {return Rgb{14,16,18};});
    const float sliderY = y - 13.f;
    canvas.paint(r.x+3,sliderY-12,r.x+r.w-3,sliderY+12,
                 [&](float px,float py) {return canvas.edge(deviceRoundedDistance({r.x+3,int(sliderY)-12,r.w-6,24},3,px,py));},
                 [&](float,float py,Rgb) {
                     return Rgb{59,62,64}*(1.13f-0.24f*clamp01((py-sliderY+12)/24));
                 });
    canvas.paint(x-7,sliderY-7,x+7,sliderY+7,
                 [&](float px,float py) {
                     return canvas.edge(std::min({box(px-x,py-sliderY-4,-6,-1,6,1),
                                                 box(px-x,py-sliderY,-6,-1,6,1),
                                                 box(px-x,py-sliderY+4,-6,-1,6,1)}));
                 },
                 [](float,float,Rgb) {return Rgb{92,95,96};});
}

void drawDeviceSidebar(SDL_Renderer* renderer, const DeviceControlProfile& profile,
                       int screenWidth, int screenHeight, float scale, DeviceKeyMask pressed,
                       const DeviceControlView& view, DeviceStick stick, bool stickOnly) {
    if(profile.style==DeviceControlStyle::newtonPi7000 && !view.bare) {
        const int rows = screenHeight + deviceControlsHeight(profile,screenWidth,view);
        Canvas hinge(sharpExpertPadHingeWidth,rows,scale);
        hinge.paint(0,0,sharpExpertPadHingeWidth,rows,[](float,float) {return 1.f;},
                    [](float x,float y,Rgb) {return Rgb{54,57,61}+Rgb{8,9,10}*clamp01(x/5)
                                                    +Rgb{2,2,2}*speckle(x,y);});
        for (int top : {18,rows-84}) {
            const SDL_Rect joint{2,top,8,64};
            hinge.paint(joint.x,joint.y,joint.x+joint.w,joint.y+joint.h,
                        [&](float x,float y) {return hinge.edge(deviceRoundedDistance(joint,3,x,y));},
                        [](float x,float,Rgb) {return Rgb{29,32,35}+Rgb{8,9,10}*clamp01((x-2)/6);});
        }
        if(auto* texture=canvasTexture(renderer,hinge)) {
            const SDL_Rect dest{int(std::lround(screenWidth*scale)),0,hinge.w,hinge.h};
            SDL_RenderCopy(renderer,texture,nullptr,&dest);
            SDL_DestroyTexture(texture);
        }
        return;
    }
    if(profile.style==DeviceControlStyle::newtonMp2x00) {
        if(!view.sideTab || view.bare)return;
        Canvas tab(profile.sideTabWidth,screenHeight,scale);
        tab.originX=-profile.sideTab.x;
        tab.originY=screenHeight;
        paintMessagePadEdge(tab,profile);
        if(auto* texture=canvasTexture(renderer,tab)) {
            const SDL_Rect dest{0,0,tab.w,tab.h};
            SDL_RenderCopy(renderer,texture,nullptr,&dest);
            SDL_DestroyTexture(texture);
        }
        return;
    }
    if(deviceLidColumns(profile)) {
        // A canvas per lid column, the screen's height, in lid units from the column's left edge;
        // the right one ends on the window's integer right edge.
        const int u=profile.unit,left=deviceScreenLeft(profile,view);
        const int right=int(left*scale)+int(screenWidth*scale);
        const int windowWidth=int(deviceControlsWidth(profile,screenWidth,view)*scale);
        for(bool second:{false,true}) {
            const float x0=second ? float(profile.lidLeft+screenWidth*u) : 0.f;
            const float x1=second ? x0+profile.lidRight : float(profile.lidLeft);
            Canvas canvas(1,1,scale/u);
            canvas.w=second ? windowWidth-right : int(left*scale);
            canvas.h=int(screenHeight*scale);
            if(x1<=x0 || canvas.w<=0 || canvas.h<=0)continue;
            canvas.pixels.assign(size_t(canvas.w)*canvas.h,Rgb{0,0,0});
            canvas.originX=-x0;
            paintLidColumn(canvas,profile,pressed,x0,x1,float(screenHeight*u));
            if(auto* texture=canvasTexture(renderer,canvas)) {
                const SDL_Rect dest{second ? right : 0,0,canvas.w,canvas.h};
                SDL_RenderCopy(renderer,texture,nullptr,&dest);
                SDL_DestroyTexture(texture);
            }
        }
        return;
    }
    const bool besideButtons=deviceSideTabBesideButtons(profile,view);
    if(besideButtons || deviceJogColumnBesideScreen(profile,view)) {
        // A CLIE's jog column, in side tab units: from the LCD's bottom beside the buttons, or from
        // the window's top beside the screen, down to the strip's foot.
        const DeviceControlTransform transform(profile,screenWidth,view);
        const int u=profile.unit,tabWidth=int(transform.left);
        const int columnTop=besideButtons ? screenHeight-profile.silkscreenHeight/u : 0;
        const int rows=screenHeight+deviceControlsHeight(profile,screenWidth,view)-columnTop;
        Canvas tab(tabWidth*u,0,scale/u);
        tab.w=int(std::lround(transform.left*scale));tab.h=int(rows*scale);
        tab.pixels.resize(size_t(tab.w)*tab.h);
        tab.originX=tabWidth*u;
        tab.originY=(columnTop-screenHeight-transform.sidebarTop)*-u;
        const float stripTop=float((transform.top-transform.sidebarTop)*u),k=transform.scale*u;
        if(p900Style(profile.style)) {
            // The phones' screens have no dark edge line, so the column is only body and keys.
            paintP900Column(tab,profile,pressed);
            if(auto* texture=canvasTexture(renderer,tab)) {
                const SDL_Rect dest{0,0,tab.w,tab.h};
                SDL_RenderCopy(renderer,texture,nullptr,&dest);
                SDL_DestroyTexture(texture);
            }
            return;
        }
        paintClieColumn(tab,profile,pressed,stripTop,k,float(deviceControlsUnits(profile,view)));
        // The dark screen-edge line where the column meets the LCD (above it beside the buttons) and
        // down its right side beside the LCD and silkscreen, the same 1.5 window pixels on every CLIE.
        {
            const float left=-tab.originX,right=tab.w/tab.s-tab.originX,top=-tab.originY;
            if(besideButtons)paintClieScreenEdge(tab,true,top,left,right,float(u));
            paintClieScreenEdge(tab,false,right,top,stripTop,float(u));
        }
        if(auto* texture=canvasTexture(renderer,tab)) {
            const SDL_Rect dest{0,int(std::lround(columnTop*scale)),tab.w,tab.h};
            SDL_RenderCopy(renderer,texture,nullptr,&dest);
            SDL_DestroyTexture(texture);
        }
        return;
    }
    const int left=deviceScreenLeft(profile,view);
    if(!left)return;
    if(deviceControlsAround(profile,view)) {
        // One canvas per panel, each the window's height, in strip units from the panel's
        // authored left edge; the right one ends on the window's integer right edge.
        const int right=int(left*scale)+int(screenWidth*scale);
        const int windowWidth=int(deviceControlsWidth(profile,screenWidth,view)*scale);
        const int rows=screenHeight+deviceJogBarHeight(profile,view);
        const auto jog=deviceJogLandscape(profile,view);
        const int tab=jog==JogLandscape::beside ? int(profile.sideTabWidth/profile.unit*scale) : 0;
        for(bool second:{false,true}) {
            const int x0=second ? profile.panelWidth : 0;
            const int x=second ? right : tab;
            Canvas canvas(profile.panelWidth,rows*profile.unit,scale/profile.unit);
            canvas.w=second ? windowWidth-right : int(left*scale)-tab;
            canvas.h=int(rows*scale);
            canvas.pixels.assign(size_t(canvas.w)*canvas.h,Rgb{0,0,0});
            canvas.originX=-float(x0);
            if(profile.style==DeviceControlStyle::tg50) {
                // The grip's keys sit where deviceAroundOffset puts them.
                DeviceButton probe{};probe.bounds.x=x0;
                const float down=float(deviceAroundOffset(profile,probe,screenWidth,screenHeight,view).y*profile.unit);
                canvas.originY=down;
                paintClieGamepadPanel(canvas,profile,pressed,float(x0),float(x0+profile.panelWidth),-down,rows*profile.unit-down);
            } else if(profile.style==DeviceControlStyle::ngage || profile.style==DeviceControlStyle::ngageQd) {
                paintNgagePanel(canvas,profile,pressed,float(x0),float(x0+profile.panelWidth),float(rows*profile.unit));
            } else {
                if(stickOnly && !zodiacStickWindow(canvas,profile,DeviceControlSection::around,float(x0),
                                                   float(x0+profile.panelWidth),screenHeight))continue;
                paintZodiacControls(canvas,profile,pressed,stick,DeviceControlSection::around,float(x0),
                                    float(x0+profile.panelWidth),float(screenHeight*profile.unit),screenHeight);
            }
            if(auto* texture=canvasTexture(renderer,canvas)) {
                const SDL_Rect dest{x+canvas.left,canvas.top,canvas.w,canvas.h};
                SDL_RenderCopy(renderer,texture,nullptr,&dest);
                SDL_DestroyTexture(texture);
            }
        }
        if(jog==JogLandscape::hidden)return;
        // The side tab on the TG50's body: a column left of the left grip, or a bar between the
        // grips under or over the screen with the tab turned on its side.
        const auto r=deviceJogLandscapeRect(profile,screenWidth,screenHeight,view);
        const auto& st=profile.sideTab;
        const int u=profile.unit;
        const bool turned=jog!=JogLandscape::beside;
        SDL_Rect dest=turned ? SDL_Rect{int(left*scale),jog==JogLandscape::under ? int(screenHeight*scale) : 0,
                                        right-int(left*scale),0}
                             : SDL_Rect{0,0,tab,int(rows*scale)};
        if(turned)dest.h=(jog==JogLandscape::under ? int(rows*scale) : int(r.h*scale))-dest.y;
        Canvas canvas(1,1,scale/u);
        canvas.w=dest.w;canvas.h=dest.h;
        canvas.pixels.assign(size_t(canvas.w)*canvas.h,Rgb{0,0,0});
        canvas.turned=turned;
        if(turned) {
            canvas.originX=-(st.x+st.w-(dest.y/scale-r.y)*u);
            canvas.originY=-(st.y+(dest.x/scale-r.x)*u);
        } else {
            canvas.originX=-(st.x-r.x*u);
            canvas.originY=-(st.y-r.y*u);
        }
        paintClieJogLandscape(canvas,profile,pressed,jog,float(rows*u));
        if(auto* texture=canvasTexture(renderer,canvas)) {
            SDL_RenderCopy(renderer,texture,nullptr,&dest);
            SDL_DestroyTexture(texture);
        }
        return;
    }
    Canvas canvas(left*profile.unit,screenHeight*profile.unit,scale/profile.unit);
    // Match the LCD's integer left edge at fractional scales.
    canvas.w=int(left*scale);
    canvas.pixels.resize(size_t(canvas.w)*canvas.h);
    canvas.originX=left*profile.unit;
    canvas.originY=screenHeight*profile.unit;
    if(maemoStyle(profile.style))paintMaemoColumn(canvas,profile,pressed,view.keyboard);
    else paintTg50Controls(canvas,profile,profile.width,pressed,view,DeviceControlTransform(profile,screenWidth,view),true);
    if(auto* texture=canvasTexture(renderer,canvas)) {
        const SDL_Rect dest{0,0,canvas.w,canvas.h};
        SDL_RenderCopy(renderer,texture,nullptr,&dest);
        SDL_DestroyTexture(texture);
    }
}

SDL_Texture* createDeviceSilkscreen(SDL_Renderer* renderer, const DeviceSilkscreen& silkscreen, float scale) {
    if(!silkscreen.count)return nullptr;
    Canvas canvas(silkscreen.width,silkscreen.height,scale/silkscreen.unit);
    paintSilkscreen(canvas,silkscreen);
    return canvasTexture(renderer,canvas);
}

namespace {
const TreoLook& treoLidLook(DeviceArt art) {
    return treoLook(art==DeviceArt::treo270 ? DeviceControlStyle::treoSlate :
                    art==DeviceArt::treo300 ? DeviceControlStyle::treoLightSilver : DeviceControlStyle::treoSilver);
}
}

SDL_Texture* createTreoLid(SDL_Renderer* renderer, DeviceArt art, float scale) {
    // The 180g's lid over its 320x120-unit Graffiti silkscreen: the body's paint, rolling at the
    // sides, a lit lip just above its lower edge and the dark gap under it.
    const auto& look=treoLidLook(art);
    const float W=320,H=120;
    Canvas canvas(int(W),int(H),scale/2);
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        Rgb c=mix(look.body*1.1f,look.body*0.98f,y/H);
        c=c+Rgb{1,1,1}*look.speck*speckle(x,y);
        const float t=std::fabs(x-W/2)/(W/2),side=clamp01(1-std::min(x,W-x)/7);
        return c*(1-0.1f*t*t)*(1-0.45f*side*side);
    });
    canvas.paint(0,H-6,W,H,[&](float,float y) {return canvas.edge(std::fabs(y-(H-3.2f))-0.5f)*0.6f;},
                 [&](float,float,Rgb) {return look.rim;});
    canvas.paint(0,H-3,W,H,[&](float,float y) {return canvas.edge(H-1.6f-y);},[&](float,float,Rgb) {return look.wall;});
    return canvasTexture(renderer,canvas);
}

void drawTreoLidWindow(SDL_Renderer* renderer, DeviceArt art, const SDL_Rect& screen) {
    const auto& look=treoLidLook(art);
    SDL_BlendMode mode;
    SDL_GetRenderDrawBlendMode(renderer,&mode);
    SDL_SetRenderDrawBlendMode(renderer,SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer,Uint8(look.rim.r),Uint8(look.rim.g),Uint8(look.rim.b),26);
    SDL_RenderFillRect(renderer,&screen);
    SDL_SetRenderDrawColor(renderer,Uint8(look.wall.r),Uint8(look.wall.g),Uint8(look.wall.b),110);
    SDL_RenderDrawRect(renderer,&screen);
    SDL_SetRenderDrawBlendMode(renderer,mode);
}

const DanaKeyboardArt& danaKeyboardArt() {
    // Rows follow the Dana User's Guide front panel figure: 17 equal top keys, then a 14.5-key
    // wide board with the arrows' lower row standing out below its right end.
    using M=DanaKeyMark;
    static const DanaKeyArt keys[] = {
        {"power",{11,10,34,34},"on/off","","",M::none,true},
        {"f1",{45,10,34,34},"F1","","",M::none,true},{"f2",{79,10,34,34},"F2","","",M::none,true},
        {"f3",{113,10,34,34},"F3","","",M::none,true},{"f4",{147,10,34,34},"F4","","",M::none,true},
        {"f5",{181,10,34,34},"F5","","",M::none,true},{"f6",{215,10,34,34},"F6","","",M::none,true},
        {"f7",{249,10,34,34},"F7","","",M::none,true},{"f8",{283,10,34,34},"F8","","",M::none,true},
        {"calendar",{317,10,34,34},"date","","new",M::none,true},
        {"address",{351,10,34,34},"address","","cancel",M::none,true},
        {"todo",{385,10,34,34},"to do","","done",M::none,true},
        {"memo",{419,10,34,34},"memo","","note",M::none,true},
        {"find",{453,10,34,34},"find","","contrast",M::none,true},
        {"menu",{487,10,34,34},"menu","","calc",M::none,true},
        {"apps",{521,10,34,34},"apps","","",M::apps,true},
        {"send",{555,10,34,34},"send","","sync",M::none,true},

        {"`",{10,46,40,40},"`","~","",M::none},{"1",{50,46,40,40},"1","!","",M::none},
        {"2",{90,46,40,40},"2","@","",M::none},{"3",{130,46,40,40},"3","#","",M::none},
        {"4",{170,46,40,40},"4","$","",M::none},{"5",{210,46,40,40},"5","%","",M::none},
        {"6",{250,46,40,40},"6","^","",M::none},{"7",{290,46,40,40},"7","&","",M::none},
        {"8",{330,46,40,40},"8","*","",M::none},{"9",{370,46,40,40},"9","(","",M::none},
        {"0",{410,46,40,40},"0",")","",M::none},{"-",{450,46,40,40},"-","_","",M::none},
        {"=",{490,46,40,40},"=","+","",M::none},
        {"backspace",{530,46,60,40},"backspace","","",M::backspace},

        {"tab",{10,86,60,40},"tab","","",M::tab},
        {"q",{70,86,40,40},"Q","","",M::none},{"w",{110,86,40,40},"W","","",M::none},
        {"e",{150,86,40,40},"E","","",M::none},{"r",{190,86,40,40},"R","","",M::none},
        {"t",{230,86,40,40},"T","","",M::none},{"y",{270,86,40,40},"Y","","",M::none},
        {"u",{310,86,40,40},"U","","",M::none},{"i",{350,86,40,40},"I","","",M::none},
        {"o",{390,86,40,40},"O","","",M::none},{"p",{430,86,40,40},"P","","",M::none},
        {"[",{470,86,40,40},"[","{","",M::none},{"]",{510,86,40,40},"]","}","",M::none},
        {"\\",{550,86,40,40},"\\","|","",M::none},

        {"caps",{10,126,70,40},"caps lock","","",M::none},
        {"a",{80,126,40,40},"A","","",M::none},{"s",{120,126,40,40},"S","","",M::none},
        {"d",{160,126,40,40},"D","","",M::none},{"f",{200,126,40,40},"F","","",M::none},
        {"g",{240,126,40,40},"G","","",M::none},{"h",{280,126,40,40},"H","","",M::none},
        {"j",{320,126,40,40},"J","","",M::none},{"k",{360,126,40,40},"K","","",M::none},
        {"l",{400,126,40,40},"L","","",M::none},{";",{440,126,40,40},";",":","",M::none},
        {"'",{480,126,40,40},"'","\"","",M::none},
        {"enter",{520,126,70,40},"enter","","ok",M::enter},

        {"lshift",{10,166,90,40},"shift","","",M::none},
        {"z",{100,166,40,40},"Z","","",M::none},{"x",{140,166,40,40},"X","","",M::none},
        {"c",{180,166,40,40},"C","","",M::none},{"v",{220,166,40,40},"V","","",M::none},
        {"b",{260,166,40,40},"B","","",M::none},{"n",{300,166,40,40},"N","","",M::none},
        {"m",{340,166,40,40},"M","","",M::none},{",",{380,166,40,40},",","<","",M::none},
        {".",{420,166,40,40},".",">","",M::none},{"/",{460,166,40,40},"/","?","",M::none},
        {"rshift",{500,166,90,40},"shift","","",M::none},

        {"ctrl",{10,206,50,40},"ctrl","","",M::none},
        {"function",{60,206,50,40},"alt\noption","","function",M::none},
        {"command",{110,206,50,40},"","","",M::command},
        {"space",{160,206,220,40},"","","",M::none},
        {"escape",{380,206,40,40},"esc","","",M::none},
        {"delete",{420,206,40,40},"del","","delete...",M::none},
        {"up",{503,206,44,40},"","","PgUp",M::up},
        {"left",{460,246,43,34},"","","show",M::left},
        {"down",{503,246,44,34},"","","PgDn",M::down},
        {"right",{547,246,43,34},"","","details",M::right},
    };
    static const DanaKeyboardArt art{600,292,keys,std::size(keys),{8,8,584,240},{458,244,134,38}};
    return art;
}

void drawDanaKeyboard(SDL_Renderer* renderer, const SDL_Rect& dest, const DanaKeysHeld& held) {
    const auto& art=danaKeyboardArt();
    if(dest.w<=0 || dest.h<=0)return;
    Canvas canvas(art.width,art.height,float(dest.w)/art.width);
    canvas.w=dest.w;canvas.h=dest.h;
    canvas.pixels.resize(size_t(canvas.w)*canvas.h);
    paintDanaKeyboard(canvas,held);
    if(auto* texture=canvasTexture(renderer,canvas)) {
        SDL_RenderCopy(renderer,texture,nullptr,&dest);
        SDL_DestroyTexture(texture);
    }
}

void drawDanaKeyCaps(SDL_Renderer* renderer,const SDL_Rect& dest,int width,int height,
                     const DanaKeyArt* keys,size_t count,const std::vector<bool>& held) {
    if(dest.w<=0||dest.h<=0||width<=0||height<=0)return;
    Canvas canvas(width,height,float(dest.w)/width);
    for(size_t i=0;i<count;++i)paintDanaKey(canvas,keys[i],i<held.size()&&held[i]);
    if(auto* texture=canvasTexture(renderer,canvas)) {
        SDL_RenderCopy(renderer,texture,nullptr,&dest);
        SDL_DestroyTexture(texture);
    }
}

// The Series 5mx family's art. The keys are the Revo's, by name and matrix place, on a wider
// keyboard of near-square keys (57 units apart, rows 54 apart, each row set in from the one above
// as on photos of the 5mx), plus the three recorder buttons (MAME's psion5mx dictaphone keys: Record
// row 6 column 0, Play row 6 column 1, Stop row 5 column 7). The real buttons are on the case's
// edge; here they sit in a row at the right of the lid's top bezel, clear of the panel. Icon names are the 5mx's programs; the MC218
// prints its own at the same places.
// Icon areas are estimates from the 695x280 panel until a tap sweep of a booted 5mx ROM checks
// them: the strip left of the LCD split into five, the bar under it System then eight of 77.
static const RevoArt& fiveMxArt(RevoLegends legends) {
    using M=RevoMark;
    const auto K=RevoPart::keyboard,S=RevoPart::silkscreen,L=RevoPart::lid;
    const SDL_Rect none{0,0,0,0};
    constexpr int u=57,r1=12,r2=66,r3=120,r4=174,r5=228,h=52;
    auto n=[&](int i) {return 18+u*i;};
    auto q=[&](int i) {return 47+u*i;};
    auto a=[&](int i) {return 90+u*i;};
    auto z=[&](int i) {return 104+u*i;};
    const int right=n(12),bar=245,barH=280-bar;
    auto b=[&](int i) {return 79+77*i;};
    static const RevoKeyArt uk[] = {
        {"esc",K,{n(0),r1,u,h},none,"Esc","","On\nOff",M::none,6,2},
        {"1",K,{n(1),r1,u,h},none,"1","!","_",M::none,5,0},{"2",K,{n(2),r1,u,h},none,"2","\"","#",M::none,4,0},
        {"3",K,{n(3),r1,u,h},none,"3","\xc2\xa3","\\",M::none,3,0},{"4",K,{n(4),r1,u,h},none,"4","$","@",M::none,2,0},
        {"5",K,{n(5),r1,u,h},none,"5","%","<",M::none,1,0},{"6",K,{n(6),r1,u,h},none,"6","^",">",M::none,0,0},
        {"7",K,{n(7),r1,u,h},none,"7","&","[",M::none,5,1},{"8",K,{n(8),r1,u,h},none,"8","*","]",M::none,4,1},
        {"9",K,{n(9),r1,u,h},none,"9","(","{",M::none,3,1},{"0",K,{n(10),r1,u,h},none,"0",")","}",M::none,2,1},
        {"del",K,{n(11),r1,u,h},none,"Del","","",M::del,1,1},

        {"q",K,{q(0),r2,u,h},none,"Q","","",M::none,5,2},{"w",K,{q(1),r2,u,h},none,"W","","",M::none,4,2},
        {"e",K,{q(2),r2,u,h},none,"E","","\xe2\x82\xac",M::none,3,2},{"r",K,{q(3),r2,u,h},none,"R","","",M::none,2,2},
        {"t",K,{q(4),r2,u,h},none,"T","","",M::none,1,2},{"y",K,{q(5),r2,u,h},none,"Y","","\xc3\x97",M::none,0,2},
        {"u",K,{q(6),r2,u,h},none,"U","","\xc3\xb7",M::none,5,3},{"i",K,{q(7),r2,u,h},none,"I","","+",M::none,4,3},
        {"o",K,{q(8),r2,u,h},none,"O","","-",M::none,3,3},{"p",K,{q(9),r2,u,h},none,"P","","=",M::none,2,3},
        {"enter",K,{q(10),r2,right-q(10),h},{a(10),r2+h,right-a(10),r3-r2},"Enter","","",M::enter,0,3},

        {"tab",K,{n(0),r3,a(0)-n(0),h},none,"Tab","","Caps",M::none,5,4},
        {"a",K,{a(0),r3,u,h},none,"A","","",M::none,4,4},{"s",K,{a(1),r3,u,h},none,"S","","",M::none,3,4},
        {"d",K,{a(2),r3,u,h},none,"D","","",M::none,2,4},{"f",K,{a(3),r3,u,h},none,"F","","",M::none,1,4},
        {"g",K,{a(4),r3,u,h},none,"G","","",M::none,0,4},{"h",K,{a(5),r3,u,h},none,"H","","",M::none,5,5},
        {"j",K,{a(6),r3,u,h},none,"J","","",M::none,4,5},{"k",K,{a(7),r3,u,h},none,"K","","",M::none,3,5},
        {"l",K,{a(8),r3,u,h},none,"L","",";",M::none,1,3},{"quote",K,{a(9),r3,u,h},none,"'","~",":",M::none,0,1},

        {"lshift",K,{n(0),r4,z(0)-n(0),h},none,"Shift","","",M::none,6,7},
        {"z",K,{z(0),r4,u,h},none,"Z","","",M::none,5,6},{"x",K,{z(1),r4,u,h},none,"X","","",M::none,4,6},
        {"c",K,{z(2),r4,u,h},none,"C","","",M::none,3,6},{"v",K,{z(3),r4,u,h},none,"V","","",M::none,2,6},
        {"b",K,{z(4),r4,u,h},none,"B","","",M::none,1,6},{"n",K,{z(5),r4,u,h},none,"N","","",M::none,0,6},
        {"m",K,{z(6),r4,u,h},none,"M","","contrast-",M::none,2,5},
        {"dot",K,{z(7),r4,u,h},none,".","?","contrast+",M::none,1,5},
        {"up",K,{z(8),r4,u,h},none,"","","PgUp",M::up,3,7},
        {"rshift",K,{z(9),r4,right-z(9),h},none,"Shift","","",M::none,6,6},

        {"ctrl",K,{n(0),r5,67,h},none,"Ctrl","","",M::none,6,4},{"fn",K,{85,r5,67,h},none,"Fn","","",M::fn,6,5},
        {"menu",K,{152,r5,67,h},none,"Menu","","Dial",M::none,6,3},
        {"space",K,{219,r5,255,h},none,"","","Backlight",M::none,4,7},
        {"comma",K,{474,r5,u,h},none,",","/","Help",M::none,2,7},{"left",K,{531,r5,u,h},none,"","","Home",M::left,1,7},
        {"down",K,{588,r5,u,h},none,"","","PgDn",M::down,0,5},{"right",K,{645,r5,u,h},none,"","","End",M::right,0,7},

        {"record",L,{618,4,28,18},none,"","","",M::record,6,0},
        {"play",L,{650,4,28,18},none,"","","",M::play,6,1},
        {"stop",L,{682,4,28,18},none,"","","",M::stop,5,7},

        {"icon-menu",S,{0,0,45,58},none,"Menu","","",M::menu,-1,-1},
        {"icon-clipboard",S,{0,58,45,53},none,"Clipboard","","",M::clipboard,-1,-1},
        {"icon-infrared",S,{0,111,45,50},none,"Infrared","","",M::infrared,-1,-1},
        {"icon-zoom-in",S,{0,161,45,52},none,"Zoom in","","",M::zoomIn,-1,-1},
        {"icon-zoom-out",S,{0,213,45,32},none,"Zoom out","","",M::zoomOut,-1,-1},
        {"icon-system",S,{0,bar,b(0),barH},none,"System","","",M::system,-1,-1},
        {"icon-word",S,{b(0),bar,77,barH},none,"Word","","",M::word,-1,-1},
        {"icon-sheet",S,{b(1),bar,77,barH},none,"Sheet","","",M::sheet,-1,-1},
        {"icon-contacts",S,{b(2),bar,77,barH},none,"Contacts","","",M::contacts,-1,-1},
        {"icon-agenda",S,{b(3),bar,77,barH},none,"Agenda","","",M::agenda,-1,-1},
        {"icon-email",S,{b(4),bar,77,barH},none,"Email","","",M::email,-1,-1},
        {"icon-calc",S,{b(5),bar,77,barH},none,"Calc","","",M::calc,-1,-1},
        {"icon-jotter",S,{b(6),bar,77,barH},none,"Jotter","","",M::jotter,-1,-1},
        {"icon-extras",S,{b(7),bar,77,barH},none,"Extras","","",M::extras,-1,-1},
    };
    using Keys=std::array<RevoKeyArt,std::size(uk)>;
    auto copy=[&](auto change) {
        Keys keys{};
        std::copy(std::begin(uk),std::end(uk),keys.begin());
        for(auto& k : keys)change(k,std::string_view(k.name));
        return keys;
    };
    // The MC218's English keymap, contrast keys and launcher strip.
    static const Keys mc218=copy([](RevoKeyArt& k,std::string_view name) {
        if(name=="lshift" || name=="rshift") {k.legend="";k.mark=M::shift;}
        if(name=="tab") {k.legend="";k.mark=M::tab;}
        struct Cap {const char* name; const char* upper; const char* fn;};
        static const Cap caps[]={{"2","\"","@"},{"3","#","\xc2\xa3"},{"4","^","$"},{"6","&",">"},
                                 {"7","/","{"},{"8","(","["},{"9",")","]"},{"0","\\","}"},
                                 {"q","","\xc2\xa1"},{"w","","\xc3\xa9"},{"e","","\xc3\xa8"},
                                 {"r","","\xc3\x97"},{"t","","\xc3\xb7"},{"y","","+"},{"u","","-"},
                                 {"i","","="},{"o","","\xc3\xb2"},{"p","","\xc3\xa5"},
                                 {"a","","\xc3\xa0"},{"s","","\xe2\x82\xac"},{"d","","\xc3\xb0"},
                                 {"f","","\xc3\xb9"},{"g","","\xc3\xac"},{"h","","contrast-"},
                                 {"j","","contrast+"},{"k","","\xc3\xa7"},
                                 {"z","","\xc2\xa8"},{"x","","`"},{"c","","\xc2\xb4"},{"v","","~"},
                                 {"b","","^"},{"n","","\xc3\xb1"},{"m","","\xc3\xb6"},
                                 {"comma","*","Help"},{"dot","?","\xc2\xbf"}};
        for(const auto& cap : caps) if(name==cap.name) {k.upper=cap.upper;k.fn=cap.fn;}
        struct Icon {const char* name; const char* legend; M mark;};
        static const Icon icons[]={{"icon-system","desktop",M::desktop},{"icon-word","contacts",M::contacts},
                                   {"icon-sheet","calendar",M::calendar},{"icon-contacts","my phone",M::phone},
                                   {"icon-agenda","message",M::message},{"icon-email","internet",M::internet},
                                   {"icon-calc","word",M::word},{"icon-jotter","sheet",M::sheet},{"icon-extras","extras",M::extras}};
        for(const auto& i : icons) if(name==i.name) {k.legend=i.legend;k.mark=i.mark;}
    });
    // The German 5mx Pro: QWERTZ (Z printed on the Y place and Y on the Z place, the matrix the
    // same), German shifted and Fn symbols and words as a photo of one shows them. The Fn legends
    // of Y X C V B are too small to read there and are left off.
    static const Keys german=copy([](RevoKeyArt& k,std::string_view name) {
        struct Legend {const char* name; const char* legend; const char* upper; const char* fn;};
        static const Legend legends[]={
            {"esc","Esc","","Ein\nAus"},{"1","1","!","_"},{"2","2","\"","/"},{"3","3","\xc2\xa7","\\"},{"4","4","$","~"},
            {"5","5","%","<"},{"6","6","&",">"},{"7","7","?","["},{"8","8","(","]"},{"9","9",")","{"},{"0","0","'","}"},
            {"del","Entf","",""},
            {"q","Q","","@"},{"w","W","","^"},{"e","E","","\xe2\x82\xac"},{"r","R","","\xc2\xb0"},{"y","Z","",""},
            {"u","U","","\xc3\xbc"},{"i","I","","\xc2\xb5"},{"o","O","","\xc3\xb6"},{"p","P","","\xc3\x9f"},
            {"tab","","","\xe2\x86\x93"},{"a","A","","\xc3\xa4"},{"h","H","","\xc3\x97"},{"j","J","","\xc3\xb7"},
            {"k","K","","+"},{"l","L","","-"},{"quote","#","*","="},
            {"lshift","","",""},{"rshift","","",""},{"z","Y","",""},{"dot",".",":","contrast+"},
            {"up","","","Bild\xe2\x86\x91"},
            {"ctrl","Strg","",""},{"menu","Men\xc3\xbc","","Wahl"},{"space","","","Hintergrundbeleuchtung"},
            {"comma",",",";","Hilfe"},{"left","","","Pos 1"},{"down","","","Bild\xe2\x86\x93"},{"right","","","Ende"},
            {"icon-sheet","Tabelle","",""},{"icon-contacts","Kontakte","",""},{"icon-email","E-Mail","",""},
            {"icon-calc","Rechner","",""},{"icon-jotter","Notiz","",""},
        };
        for(const auto& l : legends) if(name==l.name) {k.legend=l.legend;k.upper=l.upper;k.fn=l.fn;}
        if(name=="lshift" || name=="rshift") k.mark=M::shift;
        if(name=="tab") k.mark=M::tab;
    });
    // The Series 5: the 5mx's keyboard and matrix (its recorder buttons too), its own icon bar
    // (System, Word, Sheet, Data, Agenda, Time, Calc, Sketch, Extras, from its Shell) and legends
    // from each ROM's keyboard tables. The UK set is the 5mx's without the euro.
    struct Series5Icon {const char* from; const char* name; RevoMark mark;};
    auto series5=[&](const Keys& base,std::array<const char*,9> names,auto change) {
        return [&base,names,change] {
            Keys keys=base;
            static const Series5Icon icons[]={
                {"icon-system","icon-system",M::system},{"icon-word","icon-word",M::word},
                {"icon-sheet","icon-sheet",M::sheet},{"icon-contacts","icon-data",M::data},
                {"icon-agenda","icon-agenda",M::agenda},{"icon-email","icon-time",M::time},
                {"icon-calc","icon-calc",M::calc},{"icon-jotter","icon-sketch",M::sketch},
                {"icon-extras","icon-extras",M::extras}};
            for(auto& k : keys) {
                for(size_t i=0;i<std::size(icons);++i)
                    if(std::string_view(k.name)==icons[i].from) {k.name=icons[i].name;k.legend=names[i];k.mark=icons[i].mark;}
                if(std::string_view(k.name)=="e" && std::strcmp(k.fn,"\xe2\x82\xac")==0)k.fn="";
                change(k,std::string_view(k.name));
            }
            return keys;
        }();
    };
    static const Keys ukKeys=copy([](RevoKeyArt&,std::string_view) {});
    static const std::array<const char*,9> english{"System","Word","Sheet","Data","Agenda","Time","Calc","Sketch","Extras"};
    static const Keys s5=series5(ukKeys,english,[](RevoKeyArt&,std::string_view) {});
    static const Keys s5Dutch=series5(ukKeys,{"System","Word","Sheet","Data","Agenda","Time","Calc","Sketch","Extra's"},
                                      [](RevoKeyArt&,std::string_view) {});
    // German: the 5mx Pro's QWERTZ caps and words, but ° under Fn on E (no euro), nothing on R,
    // and the comma and full stop keys the other way round (, ; left of the up arrow, . : right of
    // Space).
    static const Keys s5German=series5(german,{"System","Word","Tabelle","Daten","Agenda","Uhr","Rechner","Skizze","Extras"},
                                       [](RevoKeyArt& k,std::string_view name) {
        if(name=="e")k.fn="\xc2\xb0";
        if(name=="r")k.fn="";
        if(name=="dot") {k.legend=",";k.upper=";";}
        if(name=="comma") {k.legend=".";k.upper=":";}
    });
    // Italian: shifted 6 to 0 and the accented letters under Fn on D to K.
    static const Keys s5Italian=series5(ukKeys,english,[](RevoKeyArt& k,std::string_view name) {
        struct Cap {const char* name; const char* upper; const char* fn;};
        static const Cap caps[]={{"6","&",">"},{"7","/","["},{"8","(","]"},{"9",")","{"},{"0","^","}"}};
        for(const auto& c : caps) if(name==c.name) {k.upper=c.upper;k.fn=c.fn;}
        struct Fn {const char* name; const char* fn;};
        static const Fn fns[]={{"d","\xc3\xa9"},{"f","\xc3\xa8"},{"g","\xc3\xac"},{"h","\xc3\xb2"},
                               {"j","\xc3\xa0"},{"k","\xc3\xb9"}};
        for(const auto& f : fns) if(name==f.name)k.fn=f.fn;
    });
    static const RevoArt ukArt{uk,std::size(uk)},mc218Art{mc218.data(),mc218.size()},germanArt{german.data(),german.size()};
    static const RevoArt s5Art{s5.data(),s5.size()},s5GermanArt{s5German.data(),s5German.size()},
                         s5ItalianArt{s5Italian.data(),s5Italian.size()},s5DutchArt{s5Dutch.data(),s5Dutch.size()};
    switch(legends) {
        case RevoLegends::mc218: return mc218Art;
        case RevoLegends::german: return germanArt;
        case RevoLegends::series5: return s5Art;
        case RevoLegends::series5German: return s5GermanArt;
        case RevoLegends::series5Italian: return s5ItalianArt;
        case RevoLegends::series5Dutch: return s5DutchArt;
        default: return ukArt;
    }
}

// The Geofox One's keyboard half, from photos of a US unit: hinge pods along the top with the
// touchpad between them, the power key, IrDA and Backlight keys and eight app keys (blank ovals,
// each with its icon printed right of it) at the upper left, a row of Extras, Menu, Zoom, Connect
// and System keys under the touchpad, the calculator keypad at the upper right and the keyboard
// (14 keys a row, 52 units apart) below. Row and column are MAME's geofox matrix (COL0 to COL7,
// bits 0 to 11); the power key isn't in it. Legends from the ROM's UK and US keyboard tables. Fn
// holds the small word printed above a key. Which app each printed icon means is read from the
// icons (MAME names the keys, not their places).
static const RevoArt& geofoxArt(RevoLegends legends) {
    using M=RevoMark;
    const auto K=RevoPart::keyboard;
    const SDL_Rect none{0,0,0,0};
    // Rows 44 apart with flat caps, right under the Extras to System row, as a front photo of a real unit.
    constexpr int u=52,h=40,r1=214,r2=258,r3=302,r4=346,r5=390,x0=26;
    auto k1=[&](int i) {return x0+u/2+u*i;};
    auto k2=[&](int i) {return x0+u*i;};
    auto k3=[&](int i) {return x0+u*3/2+u*i;};
    // Keypad: four columns 46 apart from 566, five rows 33 apart from 44.
    auto px=[&](int i) {return 566+46*i;};
    auto py=[&](int i) {return 44+33*i;};
    auto app=[&](int c,int r) {return SDL_Rect{80+70*c,50+38*r,30,22};};
    // Five keys 56 apart, centred under the touchpad.
    auto strip=[&](int i) {
        const auto& t=revoGeofoxTouchpadFrame;
        return SDL_Rect{t.x+t.w/2-(56*4+52)/2+56*i,178,52,20};
    };
    static const RevoKeyArt uk[] = {
        {"1",K,{k1(0),r1,u,h},none,"1","!","",M::none,0,4},{"2",K,{k1(1),r1,u,h},none,"2","\"","",M::none,1,4},
        {"3",K,{k1(2),r1,u,h},none,"3","\xc2\xa3","",M::none,2,4},{"4",K,{k1(3),r1,u,h},none,"4","$","",M::none,3,4},
        {"5",K,{k1(4),r1,u,h},none,"5","%","",M::none,4,4},{"6",K,{k1(5),r1,u,h},none,"6","^","",M::none,5,4},
        {"7",K,{k1(6),r1,u,h},none,"7","&","",M::none,6,4},{"8",K,{k1(7),r1,u,h},none,"8","*","",M::none,7,4},
        {"9",K,{k1(8),r1,u,h},none,"9","(","",M::none,8,4},{"0",K,{k1(9),r1,u,h},none,"0",")","",M::none,9,4},
        {"minus",K,{k1(10),r1,u,h},none,"-","_","",M::none,10,3},{"equals",K,{k1(11),r1,u,h},none,"=","+","",M::none,11,3},
        {"del",K,{k1(12),r1,x0+14*u-k1(12),h},none,"","","Del",M::del,11,7},

        {"hash",K,{k2(0),r2,u,h},none,"#","~","",M::none,0,3},
        {"q",K,{k2(1),r2,u,h},none,"Q","","",M::none,1,3},{"w",K,{k2(2),r2,u,h},none,"W","","",M::none,2,3},
        {"e",K,{k2(3),r2,u,h},none,"E","","",M::none,3,3},{"r",K,{k2(4),r2,u,h},none,"R","","",M::none,4,3},
        {"t",K,{k2(5),r2,u,h},none,"T","","",M::none,5,3},{"y",K,{k2(6),r2,u,h},none,"Y","","",M::none,6,3},
        {"u",K,{k2(7),r2,u,h},none,"U","","",M::none,7,3},{"i",K,{k2(8),r2,u,h},none,"I","","",M::none,8,3},
        {"o",K,{k2(9),r2,u,h},none,"O","","",M::none,9,3},{"p",K,{k2(10),r2,u,h},none,"P","","",M::none,10,2},
        {"lbracket",K,{k2(11),r2,u,h},none,"[","{","",M::none,11,2},{"rbracket",K,{k2(12),r2,u,h},none,"]","}","",M::none,11,6},
        {"backslash",K,{k2(13),r2,u,h},none,"\\","|","",M::none,7,5},

        {"tab",K,{x0,r3,k3(0)-x0,h},none,"Tab","","Caps",M::none,0,2},
        {"a",K,{k3(0),r3,u,h},none,"A","","",M::none,1,2},{"s",K,{k3(1),r3,u,h},none,"S","","",M::none,2,2},
        {"d",K,{k3(2),r3,u,h},none,"D","","",M::none,3,2},{"f",K,{k3(3),r3,u,h},none,"F","","",M::none,4,2},
        {"g",K,{k3(4),r3,u,h},none,"G","","",M::none,5,2},{"h",K,{k3(5),r3,u,h},none,"H","","",M::none,6,2},
        {"j",K,{k3(6),r3,u,h},none,"J","","",M::none,7,2},{"k",K,{k3(7),r3,u,h},none,"K","","",M::none,8,2},
        {"l",K,{k3(8),r3,u,h},none,"L","","",M::none,9,2},
        {"semicolon",K,{k3(9),r3,u,h},none,";",":","",M::none,10,1},{"quote",K,{k3(10),r3,u,h},none,"'","@","",M::none,11,1},
        {"enter",K,{k3(11),r3,x0+14*u-k3(11),h},none,"","","",M::enter,11,5},

        {"lshift",K,{x0,r4,k3(0)-x0,h},none,"Shift","","",M::none,0,1},
        {"z",K,{k3(0),r4,u,h},none,"Z","","",M::none,1,1},{"x",K,{k3(1),r4,u,h},none,"X","","",M::none,2,1},
        {"c",K,{k3(2),r4,u,h},none,"C","","",M::none,3,1},{"v",K,{k3(3),r4,u,h},none,"V","","",M::none,4,1},
        {"b",K,{k3(4),r4,u,h},none,"B","","",M::none,5,1},{"n",K,{k3(5),r4,u,h},none,"N","","",M::none,6,1},
        {"m",K,{k3(6),r4,u,h},none,"M","","",M::none,7,1},
        {"comma",K,{k3(7),r4,u,h},none,",","<","Contrast",M::none,8,1},
        {"dot",K,{k3(8),r4,u,h},none,".",">","",M::none,9,1},
        {"slash",K,{k3(9),r4,u,h},none,"/","?","Ins",M::none,10,0},
        {"up",K,{k3(10),r4,u,h},none,"","","PgUp",M::up,11,0},
        {"rshift",K,{k3(11),r4,x0+14*u-k3(11),h},none,"Shift","","",M::none,11,4},

        {"esc",K,{k2(0),r5,u,h},none,"Esc","","",M::none,0,0},{"fn",K,{k2(1),r5,u,h},none,"Fn","","",M::none,1,0},
        {"ctrl",K,{k2(2),r5,u,h},none,"Ctrl","","",M::none,2,0},
        {"space",K,{k2(3),r5,k3(10)-k2(3)-u,h},none,"","","",M::none,4,0},
        {"left",K,{k3(9),r5,u,h},none,"","","Home",M::left,7,0},{"down",K,{k3(10),r5,u,h},none,"","","PgDn",M::down,8,0},
        {"right",K,{k3(11),r5,x0+14*u-k3(11),h},none,"","","End",M::right,9,0},

        {"pad-7",K,{px(0),py(0),46,33},none,"7","","",M::none,7,7},{"pad-8",K,{px(1),py(0),46,33},none,"8","","",M::none,8,7},
        {"pad-9",K,{px(2),py(0),46,33},none,"9","","",M::none,9,7},
        {"pad-divide",K,{px(3),py(0),46,33},none,"\xc3\xb7","","",M::none,10,7},
        {"pad-4",K,{px(0),py(1),46,33},none,"4","","",M::none,7,6},{"pad-5",K,{px(1),py(1),46,33},none,"5","","",M::none,8,6},
        {"pad-6",K,{px(2),py(1),46,33},none,"6","","",M::none,9,6},
        {"pad-times",K,{px(3),py(1),46,33},none,"\xc3\x97","","",M::none,10,6},
        {"pad-1",K,{px(0),py(2),46,33},none,"1","","",M::none,6,7},{"pad-2",K,{px(1),py(2),46,33},none,"2","","",M::none,8,5},
        {"pad-3",K,{px(2),py(2),46,33},none,"3","","MIN",M::none,9,5},
        {"pad-minus",K,{px(3),py(2),46,33},none,"-","","M-",M::none,10,5},
        {"pad-0",K,{px(0),py(3),46,33},none,"0","","",M::none,6,6},{"pad-dot",K,{px(1),py(3),46,33},none,".","","%",M::none,5,6},
        {"pad-equals",K,{px(2),py(3),46,33},none,"=","","MR",M::none,4,6},
        {"pad-plus",K,{px(3),py(3),46,66},none,"+","","M+",M::none,10,4},
        {"pad-ac",K,{px(1),py(4),46,33},none,"AC","","",M::none,5,7},{"pad-c",K,{px(2),py(4),46,33},none,"C","","",M::none,4,7},

        {"power",K,{18,52,38,38},none,"","","",M::power,-1,-1},
        {"irda",K,{20,126,30,22},none,"","","",M::infrared,0,6},
        {"backlight",K,{20,164,30,22},none,"","","",M::backlight,0,5},
        {"app-mail",K,app(0,0),none,"","","",M::email,0,7},{"app-www",K,app(1,0),none,"","","",M::internet,3,6},
        {"app-sheet",K,app(0,1),none,"","","",M::sheet,2,6},{"app-filer",K,app(1,1),none,"","","",M::filer,2,7},
        {"app-time",K,app(0,2),none,"","","",M::time,1,6},{"app-calc",K,app(1,2),none,"","","",M::calc,1,7},
        {"app-calendar",K,app(0,3),none,"","","",M::calendar,1,5},{"app-word",K,app(1,3),none,"","","",M::word,2,5},
        {"extras",K,strip(0),none,"Extras","","Help",M::none,3,7},{"menu",K,strip(1),none,"Menu","","",M::none,3,5},
        {"zoom",K,strip(2),none,"Zoom","","Zoom\xc2\xb1",M::none,4,5},{"connect",K,strip(3),none,"Connect","","Hang Up",M::none,5,5},
        {"system",K,strip(4),none,"System","","App",M::none,6,5},
    };
    // US caps: @ on 2, # on 3, " on the quote key and ` ~ left of Q.
    static const auto us=[] {
        std::array<RevoKeyArt,std::size(uk)> keys{};
        std::copy(std::begin(uk),std::end(uk),keys.begin());
        for(auto& k : keys) {
            const std::string_view name=k.name;
            if(name=="2")k.upper="@";
            if(name=="3")k.upper="#";
            if(name=="quote")k.upper="\"";
            if(name=="hash") {k.legend="`";k.upper="~";}
        }
        return keys;
    }();
    static const RevoArt ukArt{uk,std::size(uk)},usArt{us.data(),us.size()};
    return legends==RevoLegends::geofoxUs ? usArt : ukArt;
}

bool revoGeofoxKey(const RevoKeyArt& key) {
    for(auto legends : {RevoLegends::geofox,RevoLegends::geofoxUs}) {
        const auto& art=geofoxArt(legends);
        if(&key>=art.keys && &key<art.keys+art.count)return true;
    }
    return false;
}

// The Oregon Osaris: the Revo's keyboard rows and caps (a photo of an open UK unit shows the same
// layout at the same pitch) on the Osaris's 7x7 matrix (column, row as the ROM's EKeyb table and
// MAME's osaris inputs give it), with Shift, Shift, Ctrl and Fn on the modifier column, placed here
// as column 7 rows 0 to 3. Legends from the ROM's English and French keyboard tables. Zones in
// digitiser units: five 60x40 printed zones left of the LCD and five right of it.
template <size_t count>
static const RevoArt& osarisArt(RevoLegends legends, const RevoKeyArt (&revo)[count]) {
    // The Revo's 53 keys and 14 icons; the Osaris takes the keys and adds its own 10 zones.
    static_assert(count==53+14,"the Osaris art copies the Revo's 53 keyboard keys");
    using M=RevoMark;
    const auto S=RevoPart::silkscreen;
    const SDL_Rect none{0,0,0,0};
    struct Place {const char* name; int column, row;};
    static const Place places[]={
        {"1",0,0},{"8",0,1},{"esc",0,2},{"u",0,3},{"tab",0,4},{"space",0,5},{"z",0,6},
        {"2",1,0},{"9",1,1},{"q",1,2},{"j",1,3},{"a",1,4},{"comma",1,5},{"x",1,6},
        {"3",2,0},{"0",2,1},{"w",2,2},{"i",2,3},{"s",2,4},{"m",2,5},{"menu",2,6},
        {"4",3,0},{"p",3,1},{"e",3,2},{"k",3,3},{"d",3,4},{"dot",3,5},{"c",3,6},
        {"5",4,0},{"quote",4,1},{"r",4,2},{"o",4,3},{"f",4,4},{"left",4,5},{"v",4,6},
        {"6",5,0},{"enter",5,1},{"t",5,2},{"l",5,3},{"g",5,4},{"down",5,5},{"b",5,6},
        {"7",6,0},{"del",6,1},{"y",6,2},{"up",6,3},{"h",6,4},{"right",6,5},{"n",6,6},
        {"lshift",7,0},{"rshift",7,1},{"ctrl",7,2},{"fn",7,3}};
    struct Legend {const char* name; const char* legend; const char* upper; const char* fn;};
    static const Legend english[]={
        {"1","1","!","{"},{"2","2","@","}"},{"3","3","#","<"},{"4","4","$",">"},{"5","5","%","["},
        {"6","6","^","]"},{"7","7","&","\xc2\xa3"},{"8","8","*","\\"},{"9","9","(","_"},{"0","0",")","\""},
        {"e","E","","\xc3\xa9"},{"y","Y","","+"},{"u","U","","-"},{"i","I","","\xc3\x97"},{"o","O","","\xc3\xb7"},
        {"p","P","","="},{"l","L","",":"},{"quote","'","~",";"},{"menu","Menu","",""},{"space","","","Backlight"},
        {"dot",".","?","contrast+"}};
    // AZERTY: A and Q, Z and W swap places, M sits right of L and the punctuation moves along the
    // bottom row. Digits with their AZERTY symbols shifted, and the French words MAME's osaris
    // French inputs give.
    static const Legend french[]={
        {"1","1","&","!"},{"2","2","\xc3\xa9","%"},{"3","3","\"","#"},{"4","4","'","~"},{"5","5","(","\xc2\xb0"},
        {"6","6",")","$"},{"7","7","\xc3\xa8","\xc2\xa3"},{"8","8","_","\\"},{"9","9","\xc3\xa7","^"},
        {"0","0","\xc3\xa0","@"},{"del","Eff","",""},
        {"q","A","",""},{"w","Z","",""},{"e","E","","\xc3\xa9"},{"u","U","","\xc3\xb9"},{"i","I","","*"},
        {"o","O","","\xc2\xb5"},{"p","P","","="},{"y","Y","",""},{"enter","Entr\xc3\xa9""e","",""},
        {"a","Q","","{"},{"s","S","","}"},{"d","D","","<"},{"f","F","",">"},{"g","G","","["},{"h","H","","]"},
        {"j","J","","+"},{"k","K","","-"},{"l","L","","\xc3\x97"},{"quote","M","","\xc3\xb7"},
        {"lshift","Maj","",""},{"rshift","Maj","",""},{"z","W","",""},{"m",",","?","contrast-"},
        {"dot",";",".","contrast+"},{"up","","","PgHt"},
        {"menu","Menu","",""},{"space","","","Espace"},{"comma",":","/","Aide"},{"left","","","D\xc3\xa9""but"},
        {"down","","","PgBs"},{"right","","","Fin"}};
    using Keys=std::array<RevoKeyArt,53+10>;
    auto make=[&](bool fr) {
        Keys keys{};
        size_t n=0;
        for(size_t i=0;i<count;++i) {
            if(revo[i].part!=RevoPart::keyboard)continue;
            RevoKeyArt k=revo[i];
            for(const auto& p : places) if(std::string_view(k.name)==p.name) {k.column=p.column;k.row=p.row;}
            if(std::string_view(k.name)=="tab") {k.legend="";k.mark=M::tab;}
            auto apply=[&](const auto& set) {
                for(const auto& l : set)
                    if(std::string_view(k.name)==l.name) {k.legend=l.legend;k.upper=l.upper;k.fn=l.fn;}
            };
            apply(english);
            if(fr)apply(french);
            if(n==53)std::abort();
            keys[n++]=k;
        }
        if(n!=53)std::abort();
        struct Zone {const char* name; const char* en; const char* fr; M mark;};
        static const Zone zones[]={
            {"icon-word","WORD","WORD",M::word},{"icon-sheet","SHEET","SHEET",M::sheet},
            {"icon-data","DATA","DATA",M::data},{"icon-agenda","AGENDA","AGENDA",M::agenda},
            {"icon-extras","EXTRAS","EXTRAS",M::extras},
            {"icon-system","","",M::system},{"icon-menu","MAIN\nMENU","MENU",M::menu},
            {"icon-clipboard","COPY,\nPASTE","COPIER\nCOLLER",M::clipboard},
            {"icon-zoom-in","ZOOM IN","ZOOM\nAVANT",M::zoomIn},{"icon-zoom-out","ZOOM OUT","ZOOM\nARRI\xc3\x88RE",M::zoomOut}};
        for(size_t i=0;i<std::size(zones);++i) {
            const int x=i<5 ? 0 : 380,y=int(i%5)*40;
            keys[n++]={zones[i].name,S,{x,y,60,40},none,fr ? zones[i].fr : zones[i].en,"","",zones[i].mark,-1,-1};
        }
        if(n!=keys.size())std::abort();
        return keys;
    };
    static const Keys en=make(false),fr=make(true);
    static const RevoArt enArt{en.data(),en.size()},frArt{fr.data(),fr.size()};
    return legends==RevoLegends::osarisFrench ? frArt : enArt;
}

// The Series 7 and netBook: rows, cap widths and UK legends follow a top-down photo of a Series 7,
// the keys filling the deck as on the real one (cells abut; the caps are inset from them); row and
// column are the Thera keyboard matrix (psion7_keys.h, names[column][row]). On/Off is the slide
// switch at the deck's top left above 1 and 2, Notify the button on the front edge under the
// arrows. Icons are in digitiser units: ten cells down each printed strip, the command icons and
// App 1 to 4 left of the LCD, the programs right of it.
static const RevoArt& series7Art() {
    using M=RevoMark;
    const auto K=RevoPart::keyboard,S=RevoPart::silkscreen;
    const SDL_Rect none{0,0,0,0};
    constexpr int r1=16,r2=72,r3=128,r4=184,r5=240,h=56;
    auto c=[](int x,int w,int row) {return SDL_Rect{x,row,w,h};};
    auto L=[](int i) {return SDL_Rect{0,48*i,81,48};};
    auto R=[](int i) {return SDL_Rect{721,48*i,62,48};};
    static const RevoKeyArt keys[] = {
        {"esc",K,c(12,53,r1),none,"Esc","","",M::none,0,7},
        {"1",K,c(65,56,r1),none,"1","!","",M::none,1,7},{"2",K,c(121,55,r1),none,"2","\"","",M::none,2,7},
        {"3",K,c(176,56,r1),none,"3","\xc2\xa3","",M::none,6,5},{"4",K,c(232,55,r1),none,"4","$","\xe2\x82\xac",M::none,2,4},
        {"5",K,c(287,56,r1),none,"5","%","",M::none,3,4},{"6",K,c(343,55,r1),none,"6","^","",M::none,3,7},
        {"7",K,c(398,56,r1),none,"7","&","",M::none,6,3},{"8",K,c(454,55,r1),none,"8","*","",M::none,3,2},
        {"9",K,c(509,56,r1),none,"9","(","",M::none,4,2},{"0",K,c(565,55,r1),none,"0",")","",M::none,4,1},
        {"minus",K,c(620,56,r1),none,"-","_","",M::none,2,1},
        {"delete",K,c(676,95,r1),none,"Delete","","",M::del,0,1},

        {"tab",K,c(12,52,r2),none,"Tab","","Caps",M::none,2,0},
        {"q",K,c(64,59,r2),none,"Q","","",M::none,1,6},{"w",K,c(123,59,r2),none,"W","","",M::none,5,6},
        {"e",K,c(182,59,r2),none,"E","","",M::none,5,5},{"r",K,c(241,59,r2),none,"R","","",M::none,1,4},
        {"t",K,c(300,59,r2),none,"T","","",M::none,4,4},{"y",K,c(359,59,r2),none,"Y","","",M::none,3,0},
        {"u",K,c(418,59,r2),none,"U","","",M::none,5,3},{"i",K,c(477,59,r2),none,"I","","",M::none,2,2},
        {"o",K,c(536,59,r2),none,"O","","",M::none,5,2},{"p",K,c(595,59,r2),none,"P","","",M::none,5,1},
        {"equals",K,c(654,59,r2),none,"=","+","",M::none,3,1},
        {"enter",K,c(713,58,r2),c(718,53,r3),"Enter","","",M::enter,0,0},

        {"backslash",K,c(12,57,r3),none,"\\","~","",M::none,7,4},
        {"a",K,c(69,59,r3),none,"A","","",M::none,2,6},{"s",K,c(128,59,r3),none,"S","","",M::none,4,6},
        {"d",K,c(187,59,r3),none,"D","","",M::none,4,5},{"f",K,c(246,59,r3),none,"F","","",M::none,1,5},
        {"g",K,c(305,59,r3),none,"G","","",M::none,5,4},{"h",K,c(364,59,r3),none,"H","","",M::none,6,7},
        {"j",K,c(423,59,r3),none,"J","","",M::none,4,3},{"k",K,c(482,59,r3),none,"K","","",M::none,1,2},
        {"l",K,c(541,59,r3),none,"L","","",M::none,6,2},
        {"semicolon",K,c(600,59,r3),none,";",":","",M::none,6,1},
        {"quote",K,c(659,59,r3),none,"'","@","",M::none,2,3},

        {"lshift",K,c(12,79,r4),none,"Shift","","",M::none,7,0},
        {"z",K,c(91,62,r4),none,"Z","","",M::none,3,6},{"x",K,c(153,62,r4),none,"X","","",M::none,6,6},
        {"c",K,c(215,61,r4),none,"C","","",M::none,3,5},{"v",K,c(276,62,r4),none,"V","","",M::none,2,5},
        {"b",K,c(338,62,r4),none,"B","","",M::none,6,4},{"n",K,c(400,62,r4),none,"N","","",M::none,6,0},
        {"m",K,c(462,62,r4),none,"M","","",M::none,3,3},
        {"comma",K,c(524,62,r4),none,",","<","contrast-",M::none,1,3},
        {"dot",K,c(586,61,r4),none,".",">","contrast+",M::none,4,7},
        {"up",K,c(647,62,r4),none,"","","Pg Up",M::up,5,7},
        {"rshift",K,c(709,62,r4),none,"Shift","","",M::none,7,1},

        {"ctrl",K,c(12,74,r5),none,"Ctrl","","",M::none,7,2},{"menu",K,c(86,61,r5),none,"Menu","","Dial",M::none,0,5},
        {"fn",K,c(147,61,r5),none,"Fn","","",M::fn,7,3},{"space",K,c(208,320,r5),none,"","","",M::none,0,4},
        {"slash",K,c(528,61,r5),none,"/","?","Help",M::none,7,5},
        {"left",K,c(589,61,r5),none,"","","Home",M::left,4,0},
        {"down",K,c(650,60,r5),none,"","","Pg Dn",M::down,5,0},
        {"right",K,c(710,61,r5),none,"","","End",M::right,1,0},

        // On/Off in the margin over 1 and 2; Notify on the front edge under Up and Down.
        {"power",K,{80,3,46,11},none,"On/Off","","",M::power,0,2},
        {"notify",K,{652,303,56,17},none,"Notify","","",M::notify,0,6},

        {"icon-menu",S,L(0),none,"Menu","","",M::menu,-1,-1},
        {"icon-clipboard",S,L(1),none,"Clipboard","","",M::clipboard,-1,-1},
        {"icon-infrared",S,L(2),none,"Infrared","","",M::infrared,-1,-1},
        {"icon-zoom-in",S,L(3),none,"Zoom in","","",M::zoomIn,-1,-1},
        {"icon-zoom-out",S,L(4),none,"Zoom out","","",M::zoomOut,-1,-1},
        {"icon-app-1",S,L(5),none,"App 1","","",M::app,-1,-1},
        {"icon-app-2",S,L(6),none,"App 2","","",M::app,-1,-1},
        {"icon-app-3",S,L(7),none,"App 3","","",M::app,-1,-1},
        {"icon-app-4",S,L(8),none,"App 4","","",M::app,-1,-1},
        {"icon-system",S,L(9),none,"System","","",M::system,-1,-1},
        {"icon-email",S,R(0),none,"Email","","",M::email,-1,-1},
        {"icon-web",S,R(1),none,"Web","","",M::internet,-1,-1},
        {"icon-word",S,R(2),none,"Word","","",M::word,-1,-1},
        {"icon-sheet",S,R(3),none,"Sheet","","",M::sheet,-1,-1},
        {"icon-contacts",S,R(4),none,"Contacts","","",M::contacts,-1,-1},
        {"icon-agenda",S,R(5),none,"Agenda","","",M::agenda,-1,-1},
        {"icon-time",S,R(6),none,"Time","","",M::time,-1,-1},
        {"icon-calc",S,R(7),none,"Calc","","",M::calc,-1,-1},
        {"icon-jotter",S,R(8),none,"Jotter","","",M::jotter,-1,-1},
        {"icon-extras",S,R(9),none,"Extras","","",M::extras,-1,-1},
    };
    static const RevoArt art{keys,std::size(keys)};
    return art;
}

// The netPad's keys, landscape: the navigation disc as a pinwheel of four sides round its centre
// press (so every part of the disc hits) in the panel left of the LCD, and the two function keys
// in the bar under it, Esc at the left. Row is the FPGA key bit (SocRevo::KeySpot). The command
// column's five icons are in digitiser units, top to bottom. Portrait is the same turned a quarter
// left, in the same order so held indexes match.
static const RevoKeyArt netPadKeys[] = {
    {"up",RevoPart::lid,{21,73,45,25},{0,0,0,0},"","","",RevoMark::up,3,0},
    {"right",RevoPart::lid,{66,73,25,45},{0,0,0,0},"","","",RevoMark::right,1,0},
    {"down",RevoPart::lid,{46,118,45,25},{0,0,0,0},"","","",RevoMark::down,0,0},
    {"left",RevoPart::lid,{21,98,25,45},{0,0,0,0},"","","",RevoMark::left,2,0},
    {"select",RevoPart::lid,{46,98,20,20},{0,0,0,0},"Enter","","",RevoMark::none,6,0},
    {"esc",RevoPart::lid,{122,275,96,34},{0,0,0,0},"Esc","","",RevoMark::none,5,0},
    {"function",RevoPart::lid,{682,275,96,34},{0,0,0,0},"Function","","",RevoMark::fn,4,0},
    {"icon-menu",RevoPart::silkscreen,{640,0,43,48},{0,0,0,0},"Menu","","",RevoMark::menu,-1,-1},
    {"icon-contrast",RevoPart::silkscreen,{640,48,43,48},{0,0,0,0},"Contrast","","",RevoMark::contrast,-1,-1},
    {"icon-zoom",RevoPart::silkscreen,{640,96,43,48},{0,0,0,0},"Zoom","","",RevoMark::zoomIn,-1,-1},
    {"icon-keyboard",RevoPart::silkscreen,{640,144,43,48},{0,0,0,0},"Keyboard","","",RevoMark::keyboard,-1,-1},
    {"icon-system",RevoPart::silkscreen,{640,192,43,48},{0,0,0,0},"System","","",RevoMark::system,-1,-1},
};
// The navigation disc's centre and radius, in lid units.
constexpr float netPadDiscX=56,netPadDiscY=108,netPadDiscR=35;
static const RevoArt& netPadArt(bool portrait) {
    static const RevoArt landscape{netPadKeys,std::size(netPadKeys)};
    if(!portrait)return landscape;
    static const auto turned=[] {
        std::array<RevoKeyArt,std::size(netPadKeys)> keys{};
        for(size_t i=0;i<keys.size();++i) {
            keys[i]=netPadKeys[i];
            // A quarter left: landscape x runs up the portrait body, y across it.
            const SDL_Rect b=keys[i].bounds;
            const int across=keys[i].part==RevoPart::lid ? revoGeometryNetPad.bodyWidth : revoGeometryNetPad.digitiserWidth;
            keys[i].bounds={b.y,across-b.x-b.w,b.h,b.w};
        }
        return keys;
    }();
    static const RevoArt art{turned.data(),turned.size()};
    return art;
}

bool revoSeries7Key(const RevoKeyArt& key) {
    const auto& art=series7Art();
    return &key>=art.keys && &key<art.keys+art.count;
}
bool revoNetPadKey(const RevoKeyArt& key) {
    for(bool portrait : {false,true}) {
        const auto& art=netPadArt(portrait);
        if(&key>=art.keys && &key<art.keys+art.count)return true;
    }
    return false;
}

// The Series 7's panel: no bezel, just the two pale printed strips either side of the LCD, ten
// cells each split by thin lines, System's cell teal. A held icon's cell goes dark with an amber
// glyph. App 1 to 4 are cards with their number in a ring.
void paintSeries7Panel(Canvas& canvas, const RevoArt& art, const RevoKeysHeld& held) {
    const auto& g=revoGeometrySeries7;
    const float W=g.digitiserWidth,H=g.digitiserHeight,lx=g.lcdX,lw=g.lcdWidth;
    const Rgb strip{204,209,212},rule{132,138,144},glyph{30,33,38};
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {return strip+Rgb{2,2,2}*speckle(x,y);});
    canvas.paint(lx,0,lx+lw,H,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{178,186,170};});
    canvas.paint(0,0,W,H,[&](float x,float) {
        return canvas.edge(std::min(std::fabs(x-lx+0.6f),std::fabs(x-lx-lw-0.6f))-0.5f);
    },[](float,float,Rgb) {return Rgb{110,116,120};});
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=RevoPart::silkscreen)continue;
        const bool down=held.Held(i);
        const SDL_Rect& b=k.bounds;
        const float x0=b.x,y0=b.y,x1=b.x+b.w,y1=b.y+b.h;
        if(k.mark==RevoMark::system || down)
            canvas.paint(x0,y0,x1,y1,[](float,float) {return 1.f;},[&](float,float,Rgb) {
                return down ? Rgb{86,90,96} : Rgb{36,158,118};
            });
        // Dividers run the strip's full width at the same heights on both sides.
        if(y1<H)
            canvas.paint(x0,y1-1.5f,x1,y1+1.5f,[&](float,float y) {return canvas.edge(std::fabs(y-y1)-0.6f);},
                         [&](float,float,Rgb) {return rule;});
        const float cx=(x0+x1)*0.5f,cy=(y0+y1)*0.5f,s=1.7f;
        const Rgb ink=down ? revoGlow : glyph;
        canvas.paint(std::max(x0,cx-15*s),std::max(y0,cy-14*s),std::min(x1,cx+15*s),std::min(y1,cy+14*s),[&](float x,float y) {
            return canvas.edge(revoIcon(k.mark,(x-cx)/s,(y-cy)/s)*s);
        },[&](float,float,Rgb) {return ink;});
        if(k.mark==RevoMark::app) {
            const char digit[]={k.name[std::strlen(k.name)-1],0};
            paintRevoText(canvas,digit,cx-5*s,cy-6*s-3,1.f,ink);
        }
    }
}

// The Series 7's keyboard deck, as wide as the panel: one body colour (slate blue-grey on the
// Series 7, charcoal on the netBook) round a near-black well the keys fill, the On/Off slide switch
// in the margin above the well (its knob slides left while held), and on the front edge the Notify
// button with the charge and notify lights. The charge light is green on mains and amber while
// charging; the notify light is red. The machine's one light byte (SocRevo::GuestAttention) shows
// notify alone while it's on.
void paintSeries7Keyboard(Canvas& canvas, RevoVariant variant, const RevoArt& art, const RevoKeysHeld& held, uint8_t light) {
    const auto& g=revoGeometrySeries7;
    const float W=g.bodyWidth,H=g.keyboardHeight;
    const bool netBook=variant==RevoVariant::netBook;
    const Rgb deck=netBook ? Rgb{66,68,73} : Rgb{76,87,104};
    const SDL_Rect body{0,0,int(W),int(H)};
    canvas.paint(0,0,W,H,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(body,y<H*0.5f ? 1.f : 14.f,x,y));
    },[&](float x,float y,Rgb) {return deck+Rgb{2,2,2}*speckle(x*0.6f,y*0.6f);});
    // The well round the keys, with a thin lit lip along its lower edge.
    const SDL_Rect well{8,14,int(W)-16,284};
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(well,6,x,y));},
                 [&](float,float y,Rgb) {return mix(Rgb{18,19,23},Rgb{28,29,34},clamp01((y-well.y)/well.h));});
    canvas.paint(0,0,W,H,[&](float x,float y) {
        return canvas.edge(std::fabs(deviceRoundedDistance(well,6,x,y)-0.8f)-0.5f)*clamp01((y-well.y-well.h*0.3f)/well.h)*0.7f;
    },[&](float,float,Rgb) {return deck*1.45f;});
    const RevoKeyLook look=revoKeyLook(variant);
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.part!=RevoPart::keyboard)continue;
        const bool down=held.Held(i);
        const SDL_Rect& b=k.bounds;
        if(k.mark==RevoMark::power) {
            // A slot with the switch's ridged knob in it.
            canvas.paint(b.x-1,b.y-1,b.x+b.w+1,b.y+b.h+1,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(b,b.h*0.5f,x,y));
            },[](float,float,Rgb) {return Rgb{16,17,21};});
            const int kw=b.w*9/20;
            const SDL_Rect knob{down ? b.x+2 : b.x+b.w-2-kw,b.y+2,kw,b.h-4};
            canvas.paint(knob.x-1,knob.y-1,knob.x+knob.w+1,knob.y+knob.h+1,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(knob,2,x,y));
            },[&](float x,float y,Rgb) {
                if(down)return revoGlow;
                const float ridge=std::fabs(std::fmod(x-knob.x+40,3.f)-1.5f)<0.5f ? 0.8f : 1.f;
                return mix(Rgb{170,176,186},Rgb{110,116,126},clamp01((y-knob.y)/knob.h))*ridge;
            });
            continue;
        }
        if(k.mark==RevoMark::notify) {
            // A low pill set into the front edge.
            canvas.paint(b.x-2,b.y-2,b.x+b.w+2,b.y+b.h+2,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(b,b.h*0.5f,x,y)-1.2f);
            },[](float,float,Rgb) {return Rgb{20,21,25};});
            const SDL_Rect cap{b.x+1,b.y+1,b.w-2,b.h-2};
            canvas.paint(b.x,b.y,b.x+b.w,b.y+b.h,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(cap,cap.h*0.5f,x,y-(down ? 0.6f : 0)));
            },[&](float x,float y,Rgb) {
                const Rgb c=mix(look.skirtTop,look.faceBottom,clamp01((y-cap.y)/cap.h))+Rgb{2,2,2}*speckle(x,y);
                return down ? c*0.7f : c;
            });
            if(down)
                canvas.paint(b.x-1,b.y-1,b.x+b.w+1,b.y+b.h+1,[&](float x,float y) {
                    return canvas.edge(std::fabs(deviceRoundedDistance(cap,cap.h*0.5f,x,y)+1)-0.6f);
                },[](float,float,Rgb) {return revoGlow;});
            continue;
        }
        paintRevoKey(canvas,k,down,look);
    }
    // The two lights right of Notify: charge, then notify.
    const bool mains=light&AttentionState::green,notify=light==AttentionState::red;
    const Rgb charge=(light&AttentionState::amber)==AttentionState::amber ? Rgb{250,170,40} : Rgb{60,215,90};
    const float ly=311.5f;
    for(int i=0;i<2;++i) {
        const float cx=717+11*i;
        const bool on=i==0 ? mains : notify;
        const Rgb lit=i==0 ? charge : Rgb{235,45,32};
        canvas.paint(cx-5,ly-5,cx+5,ly+5,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-ly)-3.6f);},
                     [&](float,float,Rgb) {return Rgb{24,25,29};});
        canvas.paint(cx-4,ly-4,cx+4,ly+4,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-ly)-2.7f);},
                     [&](float x,float y,Rgb) {
            if(!on)return Rgb{54,56,60};
            return mix(lit,Rgb{255,240,220},clamp01(1-std::hypot(x-cx+0.8f,y-ly+0.8f)/2.7f)*0.6f);
        });
    }
}

// The netPad: one moulded slate blue shell filling the window, its ends swelling into slightly
// darker rubber grips that curve round the corners and fade into the shell, the navigation disc in
// a pocket on the left end and the function keys in oval pockets on the long edge near each end,
// then the LCD and its pale printed command column (System's cell teal). Painted in landscape
// units; in portrait the canvas is turned a quarter left, and the column's icons are turned back
// upright.
void paintNetPad(Canvas& canvas, const RevoKeysHeld& held, bool portrait) {
    const auto& g=revoGeometryNetPad;
    const float W=g.bodyWidth,H=g.lidHeight,px=g.panelX,py=g.panelY,lw=g.lcdWidth,lh=g.lcdHeight;
    const float rightEnd=px+g.digitiserWidth;
    if(portrait) {
        canvas.turned=true;
        canvas.originX=-W;
    }
    const Rgb shell{74,98,140},rubber{56,72,106};
    // How far a point is into a grip, 0 on the shell to 1 on the rubber. Each grip's inner edge
    // curves out towards the corners, where the swelling wraps round them.
    auto grip=[&](float x,float y) {
        const float t=(y-H*0.5f)/(H*0.5f);
        const float leftEdge=px+4+18*t*t,rightEdge=rightEnd-2-12*t*t;
        return std::max(clamp01((leftEdge-x)/14+0.5f),clamp01((x-rightEdge)/10+0.5f));
    };
    canvas.paint(0,0,W,H,[](float,float) {return 1.f;},[&](float x,float y,Rgb) {
        const float gr=grip(x,y);
        // Rounded moulding: the shell darkens towards its long edges and the grips towards the ends.
        const float edge=std::min(y,H-y),end=std::min(x,W-x);
        const float shade=1-0.16f*clamp01(1-edge/14)-0.14f*clamp01(1-end/18)*gr;
        return mix(shell,rubber,gr*gr*(3-2*gr))*shade+Rgb{2,2,2}*speckle(x*0.6f,y*0.6f);
    });
    // A soft light along each grip's swelling where it meets the shell.
    canvas.paint(0,0,W,H,[&](float x,float y) {
        const float gr=grip(x,y);
        return clamp01(1-std::fabs(gr-0.35f)*5)*0.18f;
    },[](float,float,Rgb) {return Rgb{150,170,205};});
    // The panel: the LCD and the command column.
    canvas.paint(px,py,px+g.digitiserWidth,py+lh,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{204,209,212};});
    canvas.paint(px,py,px+lw,py+lh,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{178,186,170};});
    canvas.paint(px+lw-1,py,px+lw+2,py+lh,[&](float x,float) {return canvas.edge(std::fabs(x-px-lw-0.6f)-0.5f);},
                 [](float,float,Rgb) {return Rgb{110,116,120};});
    const Rgb glyph{30,33,38};
    for(size_t i=0;i<std::size(netPadKeys);++i) {
        const auto& k=netPadKeys[i];
        const bool down=held.Held(i);
        const SDL_Rect& b=k.bounds;
        if(k.part==RevoPart::silkscreen) {
            const float x0=px+b.x,y0=py+b.y,x1=x0+b.w,y1=y0+b.h;
            if(k.mark==RevoMark::system || down)
                canvas.paint(x0,y0,x1,y1,[](float,float) {return 1.f;},[&](float,float,Rgb) {
                    return down ? Rgb{86,90,96} : Rgb{36,158,118};
                });
            if(y1<py+lh)
                canvas.paint(x0,y1-1.5f,x1,y1+1.5f,[&](float,float y) {return canvas.edge(std::fabs(y-y1)-0.6f);},
                             [](float,float,Rgb) {return Rgb{132,138,144};});
            const float cx=(x0+x1)*0.5f,cy=(y0+y1)*0.5f,s=1.45f;
            canvas.paint(x0,y0,x1,y1,[&](float x,float y) {
                // Upright on the portrait body: across it is landscape y, down it landscape -x.
                const float u=portrait ? y-cy : x-cx,v=portrait ? cx-x : y-cy;
                return canvas.edge(revoIcon(k.mark,u/s,v/s)*s);
            },[&](float,float,Rgb) {return down ? revoGlow : glyph;});
            continue;
        }
        if(k.mark==RevoMark::none && k.row==6)continue;
        if(k.mark==RevoMark::up || k.mark==RevoMark::down || k.mark==RevoMark::left || k.mark==RevoMark::right)continue;
        // A function key: an oval pocket with a ridged pill key in it.
        const float cx=b.x+b.w*0.5f,cy=b.y+b.h*0.5f,a=b.w*0.5f,e=b.h*0.5f;
        auto pocket=[&](float x,float y) {
            // An ellipse, its distance scaled near enough for an edge.
            const float u=(x-cx)/a,v=(y-cy)/e,k=std::hypot(u,v);
            return (k-1)*std::min(a,e);
        };
        canvas.paint(b.x-2,b.y-2,b.x+b.w+2,b.y+b.h+2,[&](float x,float y) {return canvas.edge(pocket(x,y));},
                     [&](float,float y,Rgb) {return mix(Rgb{30,38,56},Rgb{58,76,108},clamp01((y-b.y)/b.h));});
        const SDL_Rect pill{int(cx-30),int(cy-10),60,20};
        canvas.paint(pill.x-2,pill.y-2,pill.x+pill.w+2,pill.y+pill.h+3,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(pill,10,x,y-1.2f))*0.4f;
        },[](float,float,Rgb) {return Rgb{8,10,16};});
        canvas.paint(pill.x-1,pill.y-1,pill.x+pill.w+1,pill.y+pill.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(pill,10,x,y-(down ? 0.6f : 0)));
        },[&](float x,float y,Rgb) {
            Rgb c=mix(Rgb{70,76,90},Rgb{32,36,46},clamp01((y-pill.y)/pill.h));
            // Three short ridges across the middle.
            if(std::fabs(y-cy)<6 && std::fabs(x-cx)<9 && std::fabs(std::fmod(x-cx+15,6.f)-3)<0.8f)c=c*0.6f;
            return down ? c*0.7f : c;
        });
        if(down)
            canvas.paint(pill.x-2,pill.y-2,pill.x+pill.w+2,pill.y+pill.h+2,[&](float x,float y) {
                return canvas.edge(std::fabs(deviceRoundedDistance(pill,10,x,y)+1.2f)-0.6f);
            },[](float,float,Rgb) {return revoGlow;});
    }
    // The navigation disc: a pocket in the grip, a dark rim, a dished face with a raised arrow on
    // each side and the centre press.
    const float cx=netPadDiscX,cy=netPadDiscY,r=netPadDiscR;
    canvas.paint(cx-r-5,cy-r-5,cx+r+5,cy+r+6,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-r-3);},
                 [&](float,float y,Rgb) {return mix(Rgb{20,24,34},Rgb{70,82,104},clamp01((y-cy+r)/(2*r)));});
    canvas.paint(cx-r-1,cy-r-1,cx+r+1,cy+r+1,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-r);},
                 [&](float,float y,Rgb) {return mix(Rgb{88,96,112},Rgb{34,38,48},clamp01((y-cy+r)/(2*r)));});
    canvas.paint(cx-r,cy-r,cx+r,cy+r,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-r+5);},
                 [&](float x,float y,Rgb) {
        const float d=std::hypot(x-cx,y-cy)/(r-5);
        return mix(Rgb{40,45,56},Rgb{58,64,78},clamp01((cy-y)/(r-5)*0.5f+0.5f))*(0.85f+0.15f*d);
    });
    auto heldRow=[&](int row) {
        for(size_t i=0;i<std::size(netPadKeys);++i)
            if(netPadKeys[i].part==RevoPart::lid && netPadKeys[i].row==row)return held.Held(i);
        return false;
    };
    const struct {RevoMark mark; float dx, dy; int row;} sides[] = {
        {RevoMark::up,0,-20,3},{RevoMark::right,20,0,1},{RevoMark::down,0,20,0},{RevoMark::left,-20,0,2}};
    for(const auto& side : sides) {
        const float ax=cx+side.dx,ay=cy+side.dy;
        const bool down=heldRow(side.row);
        // A small filled triangle pointing out.
        float u0=0,v0=-1;
        if(side.mark==RevoMark::down)v0=1;
        if(side.mark==RevoMark::left) {u0=-1;v0=0;}
        if(side.mark==RevoMark::right) {u0=1;v0=0;}
        canvas.paint(ax-7,ay-7,ax+7,ay+7,[&](float x,float y) {
            const float u=x-ax,v=y-ay;
            const float along=u*u0+v*v0,across=u*v0-v*u0;
            return canvas.edge(polygon<3>(across,-along,{{{0,-4.2f},{4.6f,3},{-4.6f,3}}}));
        },[&](float,float,Rgb) {return down ? revoGlow : Rgb{176,184,198};});
    }
    const bool press=heldRow(6);
    canvas.paint(cx-12,cy-12,cx+12,cy+12,[&](float x,float y) {return canvas.edge(std::hypot(x-cx,y-cy)-10);},
                 [&](float,float y,Rgb) {
        const Rgb c=mix(Rgb{30,34,44},Rgb{84,92,108},clamp01((y-cy+10)/20));
        return press ? c*0.7f : c;
    });
    if(press)
        canvas.paint(cx-12,cy-12,cx+12,cy+12,[&](float x,float y) {return canvas.edge(std::fabs(std::hypot(x-cx,y-cy)-9.4f)-0.6f);},
                     [](float,float,Rgb) {return revoGlow;});
}

const RevoArt& revoArt(RevoLegends legends) {
    switch(revoFamily(legends)) {
        case RevoFamily::series7: return series7Art();
        case RevoFamily::netPad: return netPadArt(false);
        case RevoFamily::netPadPortrait: return netPadArt(true);
        case RevoFamily::fiveMx: case RevoFamily::series5: return fiveMxArt(legends);
        case RevoFamily::geofox: return geofoxArt(legends);
        default: break;
    }
    // Rows, cap sizes and legends follow photos of the Revo; row and column are the Windermere
    // keyboard matrix (port A bit, KSCAN column) as MAME's psion5mx inputs give it. The matrix
    // places left unused are the 5mx's dictaphone keys. Silkscreen icons are in digitiser units at
    // the areas EPOC answers to (a tap sweep of the 1.06(390) ROM, LCD at (45,5)): five icons left
    // of the LCD, System under them and eight icons under the LCD.
    using M=RevoMark;
    const auto K=RevoPart::keyboard,S=RevoPart::silkscreen;
    const SDL_Rect none{0,0,0,0};
    constexpr int u=44,r1=14,r2=57,r3=100,r4=143,r5=186,h=43,w=46;
    auto n=[&](int i) {return 11+u*i;};
    auto q=[&](int i) {return 26+w*i;};
    auto a=[&](int i) {return 43+w*i;};
    auto z=[&](int i) {return 77+u*i;};
    static const RevoKeyArt uk[] = {
        {"esc",K,{n(0),r1,u,h},none,"Esc","","On\nOff",M::none,6,2},
        {"1",K,{n(1),r1,u,h},none,"1","!","_",M::none,5,0},{"2",K,{n(2),r1,u,h},none,"2","\"","#",M::none,4,0},
        {"3",K,{n(3),r1,u,h},none,"3","\xc2\xa3","\\",M::none,3,0},{"4",K,{n(4),r1,u,h},none,"4","$","~",M::none,2,0},
        {"5",K,{n(5),r1,u,h},none,"5","%","<",M::none,1,0},{"6",K,{n(6),r1,u,h},none,"6","^",">",M::none,0,0},
        {"7",K,{n(7),r1,u,h},none,"7","&","[",M::none,5,1},{"8",K,{n(8),r1,u,h},none,"8","*","]",M::none,4,1},
        {"9",K,{n(9),r1,u,h},none,"9","(","{",M::none,3,1},{"0",K,{n(10),r1,u,h},none,"0",")","}",M::none,2,1},
        {"del",K,{n(11),r1,u,h},none,"Del","","",M::del,1,1},

        {"q",K,{q(0),r2,w,h},none,"Q","","",M::none,5,2},{"w",K,{q(1),r2,w,h},none,"W","","",M::none,4,2},
        {"e",K,{q(2),r2,w,h},none,"E","","\xe2\x82\xac",M::none,3,2},{"r",K,{q(3),r2,w,h},none,"R","","",M::none,2,2},
        {"t",K,{q(4),r2,w,h},none,"T","","",M::none,1,2},{"y",K,{q(5),r2,w,h},none,"Y","","\xc3\x97",M::none,0,2},
        {"u",K,{q(6),r2,w,h},none,"U","","\xc3\xb7",M::none,5,3},{"i",K,{q(7),r2,w,h},none,"I","","+",M::none,4,3},
        {"o",K,{q(8),r2,w,h},none,"O","","-",M::none,3,3},{"p",K,{q(9),r2,w,h},none,"P","","=",M::none,2,3},
        {"enter",K,{q(10),r2,n(12)-q(10),h},{a(10),r3,n(12)-a(10),h},"Enter","","",M::enter,0,3},

        {"tab",K,{n(0),r3,a(0)-n(0),h},none,"Tab","","Caps",M::none,5,4},
        {"a",K,{a(0),r3,w,h},none,"A","","",M::none,4,4},{"s",K,{a(1),r3,w,h},none,"S","","",M::none,3,4},
        {"d",K,{a(2),r3,w,h},none,"D","","",M::none,2,4},{"f",K,{a(3),r3,w,h},none,"F","","",M::none,1,4},
        {"g",K,{a(4),r3,w,h},none,"G","","",M::none,0,4},{"h",K,{a(5),r3,w,h},none,"H","","",M::none,5,5},
        {"j",K,{a(6),r3,w,h},none,"J","","",M::none,4,5},{"k",K,{a(7),r3,w,h},none,"K","","",M::none,3,5},
        {"l",K,{a(8),r3,w,h},none,"L","",";",M::none,1,3},{"quote",K,{a(9),r3,w,h},none,"'","@",":",M::none,0,1},

        {"lshift",K,{n(0),r4,z(0)-n(0),h},none,"Shift","","",M::none,6,7},
        {"z",K,{z(0),r4,u,h},none,"Z","","",M::none,5,6},{"x",K,{z(1),r4,u,h},none,"X","","",M::none,4,6},
        {"c",K,{z(2),r4,u,h},none,"C","","",M::none,3,6},{"v",K,{z(3),r4,u,h},none,"V","","",M::none,2,6},
        {"b",K,{z(4),r4,u,h},none,"B","","",M::none,1,6},{"n",K,{z(5),r4,u,h},none,"N","","",M::none,0,6},
        {"m",K,{z(6),r4,u,h},none,"M","","contrast-",M::none,2,5},
        {"dot",K,{z(7),r4,u,h},none,".","?","contrast+",M::none,1,5},
        {"up",K,{z(8),r4,u,h},none,"","","PgUp",M::up,3,7},
        {"rshift",K,{z(9),r4,n(12)-z(9),h},none,"Shift","","",M::none,6,6},

        {"ctrl",K,{n(0),r5,48,h},none,"Ctrl","","",M::none,6,4},{"fn",K,{59,r5,48,h},none,"Fn","","",M::fn,6,5},
        {"menu",K,{107,r5,48,h},none,"Menu","","Dial",M::none,6,3},{"space",K,{155,r5,208,h},none,"","","",M::none,4,7},
        {"comma",K,{363,r5,u,h},none,",","/","Help",M::none,2,7},{"left",K,{407,r5,u,h},none,"","","Home",M::left,1,7},
        {"down",K,{451,r5,u,h},none,"","","PgDn",M::down,0,5},{"right",K,{495,r5,u,h},none,"","","End",M::right,0,7},

        {"icon-menu",S,{0,0,41,39},none,"Menu","","",M::menu,-1,-1},
        {"icon-clipboard",S,{0,39,41,36},none,"Clipboard","","",M::clipboard,-1,-1},
        {"icon-infrared",S,{0,75,41,34},none,"Infrared","","",M::infrared,-1,-1},
        {"icon-zoom-in",S,{0,109,41,35},none,"Zoom in","","",M::zoomIn,-1,-1},
        {"icon-zoom-out",S,{0,144,41,21},none,"Zoom out","","",M::zoomOut,-1,-1},
        {"icon-system",S,{0,170,66,38},none,"System","","",M::system,-1,-1},
        {"icon-contacts",S,{66,170,58,38},none,"Contacts","","",M::contacts,-1,-1},
        {"icon-agenda",S,{124,170,58,38},none,"Agenda","","",M::agenda,-1,-1},
        {"icon-email",S,{182,170,58,38},none,"Email","","",M::email,-1,-1},
        {"icon-phone",S,{240,170,58,38},none,"Phone","","",M::phone,-1,-1},
        {"icon-time",S,{298,170,58,38},none,"Time","","",M::time,-1,-1},
        {"icon-calc",S,{356,170,57,38},none,"Calc","","",M::calc,-1,-1},
        {"icon-jotter",S,{413,170,57,38},none,"Jotter","","",M::jotter,-1,-1},
        {"icon-extras",S,{470,170,57,38},none,"Extras","","",M::extras,-1,-1},
    };
    // US caps differ on 2, 3, 4, L (no Fn legend), the key right of L, comma, full stop and Tab (arrows
    // over Caps), as on a US Mako.
    static const auto us=[] {
        std::array<RevoKeyArt,std::size(uk)> keys{};
        std::copy(std::begin(uk),std::end(uk),keys.begin());
        for(auto& k : keys) {
            const std::string_view name=k.name;
            if(name=="2") {k.upper="@";k.fn="~";}
            if(name=="3") {k.upper="#";k.fn="\\";}
            if(name=="4") {k.upper="$";k.fn="/";}
            if(name=="l") k.fn="";
            if(name=="tab") {k.legend="";k.mark=M::tab;}
            if(name=="quote") {k.legend=":";k.upper="\"";k.fn=";";}
            if(name=="comma") k.upper="?";
            if(name=="dot") k.upper="'";
        }
        return keys;
    }();
    if(revoFamily(legends)==RevoFamily::osaris)return osarisArt(legends,uk);
    static const RevoArt ukArt{uk,std::size(uk)},usArt{us.data(),us.size()};
    return legends==RevoLegends::us ? usArt : ukArt;
}

const char* revoIconName(RevoVariant variant, const RevoKeyArt& key) {
    if(variant!=RevoVariant::psion618c || key.part!=RevoPart::silkscreen)return key.legend;
    // From the 618c's icon bar, as MAME's psion618c layout gives it.
    switch(key.mark) {
        case RevoMark::system: return "\xe7\xb3\xbb\xe7\xb5\xb1";
        case RevoMark::contacts: return "\xe9\x80\xa3\xe7\xb5\xa1\xe4\xba\xba";
        case RevoMark::agenda: return "\xe6\x97\xa5\xe7\xa8\x8b";
        case RevoMark::email: return "\xe9\x9b\xbb\xe5\xad\x90\xe9\x83\xb5\xe4\xbb\xb6";
        case RevoMark::phone: return "\xe9\x9b\xbb\xe8\xa9\xb1";
        case RevoMark::time: return "\xe6\x99\x82\xe9\x96\x93";
        case RevoMark::calc: return "\xe8\xa8\x88\xe7\xae\x97\xe5\x99\xa8";
        case RevoMark::jotter: return "\xe7\xad\x86\xe8\xa8\x98\xe6\x9c\xac";
        case RevoMark::extras: return "\xe5\x85\xb6\xe5\xae\x83\xe5\x8a\x9f\xe8\x83\xbd";
        default: return "";
    }
}

void drawRevoControls(SDL_Renderer* renderer, const RevoLayout& layout, RevoVariant variant,
                      const RevoKeysHeld& held, uint8_t light) {
    const auto& art=revoArt(revoDefaultLegends(variant));
    // One canvas per part at window pixels, in that part's units. Only what's inside the body is
    // copied: with the keyboard hidden the lid runs past it.
    auto draw=[&](const SDL_Rect& dest,float units,auto paint) {
        if(dest.w<=0 || dest.h<=0)return;
        SDL_Rect shown;
        if(!SDL_IntersectRect(&dest,&layout.body,&shown))return;
        Canvas canvas(1,1,float(dest.w)/units);
        canvas.w=dest.w;canvas.h=dest.h;
        canvas.pixels.assign(size_t(canvas.w)*canvas.h,Rgb{0,0,0});
        paint(canvas);
        if(auto* texture=canvasTexture(renderer,canvas)) {
            const SDL_Rect source{shown.x-dest.x,shown.y-dest.y,shown.w,shown.h};
            SDL_RenderCopy(renderer,texture,&source,&shown);
            SDL_DestroyTexture(texture);
        }
    };
    const float units=float(revoGeometry(variant).bodyWidth);
    const RevoFamily family=revoFamily(variant);
    draw(layout.lid,units,[&](Canvas& c) {
        switch(family) {
            case RevoFamily::fiveMx: case RevoFamily::series5: paintFiveMxLid(c,variant,art,held,layout.keyboard.w>0);break;
            case RevoFamily::osaris: paintOsarisLid(c,variant,art,held,layout.keyboard.w>0);break;
            case RevoFamily::geofox: paintGeofoxLid(c,variant,layout.keyboard.w>0);break;
            case RevoFamily::series7: paintSeries7Panel(c,art,held);break;
            case RevoFamily::netPad: case RevoFamily::netPadPortrait:
                paintNetPad(c,held,family==RevoFamily::netPadPortrait);
                break;
            default: paintRevoLid(c,variant,art,held,layout.keyboard.w>0);
        }
    });
    draw(layout.keyboard,units,[&](Canvas& c) {
        if(family==RevoFamily::geofox)paintGeofoxKeyboard(c,variant,art,held);
        else if(family==RevoFamily::series7)paintSeries7Keyboard(c,variant,art,held,light);
        else paintRevoKeyboard(c,variant,art,held,light);
    });
}

const ZaurusArt& zaurusArt() {
    // Keyboard rows, cap sizes and printed legends, Japanese included, follow photos of the
    // SL-C3000 and C1000 (the same keyboard); row and column are the Spitz keyboard matrix (the
    // Linux spitz keymap). Kana and Zen/Han are the matrix's two Japanese keys in that order. The
    // hard icons are printed on the bezel and aren't in the matrix.
    using M=ZaurusMark;
    const auto K=ZaurusPart::keyboard,I=ZaurusPart::icons,S=ZaurusPart::side;
    static const ZaurusKeyArt keys[] = {
        {"1",K,{47,29,34,26},"1","!","zoom-",M::none,0,1},{"2",K,{94,29,34,26},"2","\"","zoom+",M::none,1,1},
        {"3",K,{140,29,34,26},"3","#","dim-",M::none,0,2},{"4",K,{187,29,34,26},"4","$","dim+",M::none,1,2},
        {"5",K,{233,29,34,26},"5","%","",M::none,0,3},{"6",K,{280,29,34,26},"6","&","あ",M::none,0,4},
        {"7",K,{326,29,34,26},"7","'","ア",M::none,0,5},{"8",K,{373,29,34,26},"8","(","ｱ",M::none,1,5},
        {"9",K,{419,29,34,26},"9",")","A",M::none,0,6},{"0",K,{466,29,34,26},"0","~","A",M::none,0,7},
        {"backspace",K,{517,29,40,26},"BS","","Del",M::backspace,0,8},

        {"q",K,{45,70,40,28},"Q","","",M::none,2,1},{"w",K,{97,70,40,28},"W","","^",M::none,3,1},
        {"e",K,{150,70,40,28},"E","","=",M::none,2,2},{"r",K,{202,70,40,28},"R","","+",M::none,1,3},
        {"t",K,{255,70,40,28},"T","","[",M::none,2,3},{"y",K,{307,70,40,28},"Y","","]",M::none,1,4},
        {"u",K,{360,70,40,28},"U","","「",M::none,2,5},{"i",K,{412,70,40,28},"I","","」",M::none,1,6},
        {"o",K,{465,70,40,28},"O","","",M::none,1,7},{"p",K,{517,70,40,28},"P","","",M::none,1,8},

        {"tab",K,{44,111,30,29},"Tab","","Caps",M::none,2,0},
        {"a",K,{86,111,39,29},"A","","",M::none,4,1},{"s",K,{139,111,39,29},"S","","",M::none,3,2},
        {"d",K,{191,111,39,29},"D","",".",M::none,4,2},{"f",K,{244,111,39,29},"F","","\\",M::none,3,3},
        {"g",K,{297,111,39,29},"G","",";",M::none,2,4},{"h",K,{349,111,39,29},"H","",":",M::none,3,5},
        {"j",K,{402,111,39,29},"J","","*",M::none,2,6},{"k",K,{454,111,39,29},"K","","¥",M::none,2,7},
        {"l",K,{507,111,39,29},"L","","|",M::none,3,7},

        {"lshift",K,{44,154,36,29},"Shift","","",M::none,4,9},
        {"z",K,{91,154,40,29},"Z","","",M::none,5,1},{"x",K,{144,154,40,29},"X","","Cut",M::none,5,2},
        {"c",K,{197,154,40,29},"C","","Copy",M::none,4,3},{"v",K,{249,154,40,29},"V","","Paste",M::none,3,4},
        {"b",K,{302,154,40,29},"B","","_",M::none,4,4},{"n",K,{354,154,40,29},"N","","",M::none,4,5},
        {"m",K,{407,154,40,29},"M","","",M::none,3,6},
        {"rshift",K,{460,154,36,29},"Shift","","",M::none,3,9},
        {"enter",K,{507,154,52,34},"Enter","","",M::enter,4,8},

        {"fn",K,{42,195,38,32},"Fn","","",M::none,5,10},{"ctrl",K,{87,195,32,32},"Ctrl","","",M::none,0,0},
        {"kana",K,{127,195,32,32},"カナ\nひら","","記号",M::none,6,1},
        {"zenhan",K,{166,195,32,32},"全/半","","漢字",M::none,6,2},
        {"minus",K,{206,195,32,32},"-","","@",M::none,5,3},
        {"space",K,{249,195,104,32},"前候補\nSpace/変換","","音訓",M::none,5,4},
        {"comma",K,{365,195,32,32},"、,","/","<",M::none,5,5},{"dot",K,{405,195,32,32},"。.","?",">",M::none,4,6},

        // The cursor ring's quarters as a pinwheel round OK, so every part of the ring hits.
        {"up",K,{449,193,68,32},"","","",M::up,5,7},{"down",K,{481,261,68,32},"","","",M::down,6,7},
        {"left",K,{449,225,32,68},"","","",M::left,6,6},{"right",K,{517,193,32,68},"","","",M::right,6,8},
        {"ok",K,{481,225,36,36},"OK","","",M::ok,6,4},{"cancel",K,{399,254,32,32},"Cancel","","",M::cancel,6,3},

        {"calendar",K,{60,261,30,30},"Calendar","","Sync",M::calendar,4,0},
        {"address",K,{114,261,30,30},"Address","","",M::address,3,0},
        {"mail",K,{169,261,30,30},"Mail","","Check",M::mail,5,0},
        {"home",K,{223,261,30,30},"Home","","",M::home,6,0},
        {"menu",K,{277,261,30,30},"Menu","","",M::menu,6,5},

        {"icon-dictionary",I,{8,6,80,52},"Dictionary","","",M::dictionary,-1,-1},
        {"icon-calendar",I,{104,6,80,52},"Calendar","","",M::calendar,-1,-1},
        {"icon-address",I,{200,6,80,52},"Address","","",M::address,-1,-1},
        {"icon-mail",I,{296,6,80,52},"Mail","","",M::mail,-1,-1},
        {"icon-home",I,{392,6,80,52},"Home","","",M::home,-1,-1},

        {"exjogup",S,{14,68,36,50},"Scroll up","","",M::jogUp,1,10},
        {"exjogdown",S,{14,118,36,50},"Scroll down","","",M::jogDown,1,9},
        {"exok",S,{14,20,36,44},"OK","","",M::ok,0,9},
        {"excancel",S,{14,172,36,44},"Cancel","","",M::cancel,0,10},
        {"expower",S,{14,320,36,44},"Power","","",M::power,-1,-1},
    };
    static const ZaurusArt art{keys,std::size(keys)};
    return art;
}

void drawZaurusControls(SDL_Renderer* renderer, const ZaurusLayout& layout, const ZaurusKeysHeld& held,
                        DeviceType5 device) {
    const auto colours = zaurusColours(device);
    // One canvas per part at window pixels, in that part's units.
    auto draw=[&](const SDL_Rect& dest,float units,auto paint) {
        if(dest.w<=0 || dest.h<=0)return;
        Canvas canvas(1,1,float(dest.w)/units);
        canvas.w=dest.w;canvas.h=dest.h;
        canvas.pixels.assign(size_t(canvas.w)*canvas.h,Rgb{0,0,0});
        paint(canvas);
        if(auto* texture=canvasTexture(renderer,canvas)) {
            SDL_RenderCopy(renderer,texture,nullptr,&dest);
            SDL_DestroyTexture(texture);
        }
    };
    draw(layout.keyboard,zaurusKeyboardWidth,[&](Canvas& c) {paintZaurusKeyboard(c,held,colours,device);});
    const bool turned=layout.style==ZaurusStyle::clamshell;
    draw(layout.icons,turned ? zaurusIconsDepth : zaurusIconsLength,[&](Canvas& c) {paintZaurusIcons(c,turned,held);});
    draw(layout.side,zaurusSideWidth,[&](Canvas& c) {paintZaurusSide(c,held,device==deviceTypeBorzoi);});
}

// Psion SIBO art (SiboControls.h). Keys reuse the Revo's caps; bodies, the application strip and
// the brand, diamond and infrared glyphs are the SIBO machines' own.
namespace {

// Keyboard matrix places by key name, from MAME's psion3a, psion3, siena and workabout input maps.
struct SiboSwitch { const char* name; int column, row; };
const SiboSwitch siboAsic9Switches[] = {
    {"enter",0,0},{"right",0,1},{"tab",0,2},{"y",0,3},{"left",0,4},{"down",0,5},{"n",0,6},{"psion",0,7},
    {"sheet",0,8},{"time",0,9},{"data",0,10},
    {"slash",1,1},{"minus",1,2},{"plus",1,3},{"0",1,4},{"p",1,5},{"colon",1,6},{"shiftLeft",1,7},
    {"calc",1,8},{"agenda",1,9},{"system",1,10},
    {"delete",2,0},{"k",2,1},{"i",2,2},{"8",2,3},{"9",2,4},{"o",2,5},{"l",2,6},{"control",2,7},
    {"jotter",2,8},{"world",2,9},{"word",2,10},
    {"comma",3,1},{"help",3,2},{"m",3,3},{"j",3,4},{"u",3,5},{"7",3,6},{"shiftRight",3,7},
    {"space",4,0},{"r",4,1},{"4",4,2},{"5",4,3},{"t",4,4},{"g",4,5},{"b",4,6},{"diamond",4,7},
    {"f",5,1},{"v",5,2},{"c",5,3},{"d",5,4},{"e",5,5},{"3",5,6},{"menu",5,7},
    {"q",6,1},{"a",6,2},{"z",6,3},{"s",6,4},{"w",6,5},{"x",6,6},
    {"1",7,1},{"2",7,2},{"6",7,3},{"period",7,4},{"up",7,5},{"h",7,6},{"esc",7,8},
};
const SiboSwitch siboPocketBook2Switches[] = {
    {"acorn",0,7},{"abacus",0,8},{"cards",0,10},{"schedule",1,9},{"desktop",1,10},{"write",2,10},
};
// The Series 3's ASIC2 columns and rows; Esc has its own input, column 10 here.
const SiboSwitch siboAsic2Switches[] = {
    {"1",0,0},{"q",0,1},{"f",0,2},{"r",0,3},{"comma",0,4},{"k",0,5},{"slash",0,6},{"right",0,7},
    {"2",1,0},{"a",1,1},{"v",1,2},{"4",1,3},{"help",1,4},{"i",1,5},{"minus",1,6},{"shiftRight",1,7},
    {"6",2,0},{"z",2,1},{"c",2,2},{"5",2,3},{"m",2,4},{"8",2,5},{"plus",2,6},{"y",2,7},
    {"period",3,0},{"menu",3,1},{"d",3,2},{"t",3,3},{"j",3,4},{"9",3,5},{"0",3,6},{"left",3,7},
    {"up",4,0},{"capsLock",4,1},{"e",4,2},{"g",4,3},{"u",4,4},{"o",4,5},{"p",4,6},{"down",4,7},
    {"h",5,0},{"x",5,1},{"3",5,2},{"b",5,3},{"7",5,4},{"l",5,5},{"colon",5,6},{"n",5,7},
    {"w",6,0},{"s",6,1},{"control",6,2},{"shiftLeft",6,3},{"psion",6,4},{"delete",6,5},{"enter",6,6},{"space",6,7},
    {"data",7,0},{"time",7,1},{"sheet",7,2},{"tab",7,7},
    {"word",8,0},{"world",8,1},
    {"system",9,0},{"agenda",9,1},{"calc",9,2},
    {"esc",10,0},
};
// The Pocket Book's application keys on the same lines; its Calc is where the Series 3's World is.
const SiboSwitch siboPocketBook1Switches[] = {
    {"acorn",6,4},{"cards",7,0},{"key2",7,2},{"write",8,0},{"calc",8,1},{"desktop",9,0},{"abacus",9,1},{"key1",9,2},
};
const SiboSwitch siboSienaSwitches[] = {
    {"pad7",0,0},{"pad6",0,1},{"pad5",0,2},{"pad4",0,3},{"pad3",0,4},{"pad2",0,5},{"pad1",0,6},{"pad0",0,7},{"onClear",0,8},
    {"w",1,0},{"d",1,1},{"c",1,2},{"space",1,3},{"semicolon",1,4},{"o",1,5},{"pad8",1,6},{"fn",1,7},{"irSend",1,8},{"word",1,9},
    {"e",2,0},{"f",2,1},{"v",2,2},{"help",2,3},{"comma",2,4},{"p",2,5},{"pad9",2,6},{"psion",2,7},{"irReceive",2,8},{"agenda",2,9},
    {"r",3,0},{"g",3,1},{"b",3,2},{"left",3,3},{"period",3,4},{"minus",3,5},{"padEquals",3,6},{"shiftLeft",3,7},{"time",3,9},
    {"t",4,0},{"h",4,1},{"n",4,2},{"down",4,3},{"up",4,4},{"enter",4,5},{"padPlus",4,6},{"shiftRight",4,7},{"world",4,9},
    {"y",5,0},{"j",5,1},{"m",5,2},{"right",5,3},{"slash",5,4},{"delete",5,5},{"padTimes",5,6},{"off",5,7},{"sheet",5,8},{"calc",5,9},
    {"q",6,0},{"s",6,1},{"x",6,2},{"diamond",6,3},{"l",6,4},{"i",6,5},{"padDivide",6,6},{"padMinus",6,7},{"esc",6,8},{"data",6,9},
    {"tab",7,0},{"a",7,1},{"z",7,2},{"menu",7,3},{"k",7,4},{"u",7,5},{"padPoint",7,6},{"control",7,7},{"system",7,9},
};
const SiboSwitch siboWorkaboutSwitches[] = {
    {"s",0,0},{"u",0,1},{"q",0,2},{"a",0,3},{"slash",0,4},{"6",0,5},{"down",0,6},{"onEsc",0,8},
    {"t",1,0},{"v",1,1},{"r",1,2},{"b",1,3},{"enter",1,4},{"minus",1,5},{"right",1,6},
    {"shift",2,0},{"w",2,1},{"g",2,2},{"c",2,3},{"1",2,4},{"7",2,5},{"delete",2,6},
    {"psion",3,0},{"x",3,1},{"h",3,2},{"d",3,3},{"2",3,4},{"8",3,5},{"tab",3,6},
    {"y",4,0},{"m",4,1},{"i",4,2},{"e",4,3},{"3",4,4},{"9",4,5},{"up",4,6},
    {"z",5,0},{"n",5,1},{"j",5,2},{"f",5,3},{"plus",5,4},{"colon",5,5},{"menu",5,6},
    {"control",6,0},{"o",6,1},{"k",6,2},{"0",6,3},{"4",6,4},{"off",6,5},{"contrast",6,6},
    {"space",7,0},{"p",7,1},{"l",7,2},{"period",7,3},{"5",7,4},{"left",7,5},{"backlight",7,6},
};
// The Workabout MX moves On/Esc to bit 7.
const SiboSwitch siboWorkaboutLaserSwitches[] = {
    {"0",1,5},{"1",6,3},{"2",7,3},{"3",0,4},{"4",2,4},{"5",3,4},
    {"6",4,4},{"7",6,4},{"8",7,4},{"9",0,5},{"minus",2,5},{"slash",5,5},
    {"period",5,4},{"scanLeft",3,5},{"scanRight",4,5},
};
const SiboSwitch siboWorkaboutMxSwitches[] = {{"onEsc",0,7}};

template <size_t N>
bool siboFind(const SiboSwitch (&table)[N], const char* name, int& column, int& row) {
    for(const auto& s:table)
        if(std::strcmp(s.name,name)==0) {column=s.column;row=s.row;return true;}
    return false;
}
void siboMatrix(SiboVariant variant, const char* name, int& column, int& row) {
    column=row=-1;
    switch(variant) {
        case SiboVariant::pocketBook2: if(siboFind(siboPocketBook2Switches,name,column,row))return; [[fallthrough]];
        case SiboVariant::series3a: case SiboVariant::series3c: case SiboVariant::series3mx:
            // The Series 3a has no Jotter key.
            if(variant==SiboVariant::series3a && std::strcmp(name,"jotter")==0)return;
            siboFind(siboAsic9Switches,name,column,row);
            return;
        case SiboVariant::pocketBook1: if(siboFind(siboPocketBook1Switches,name,column,row))return; [[fallthrough]];
        case SiboVariant::series3: siboFind(siboAsic2Switches,name,column,row);return;
        case SiboVariant::siena: siboFind(siboSienaSwitches,name,column,row);return;
        case SiboVariant::workaboutLaser: if(siboFind(siboWorkaboutLaserSwitches,name,column,row))return; [[fallthrough]];
        case SiboVariant::workaboutMx: if(variant==SiboVariant::workaboutMx && siboFind(siboWorkaboutMxSwitches,name,column,row))return; [[fallthrough]];
        case SiboVariant::workabout: siboFind(siboWorkaboutSwitches,name,column,row);return;
    }
}

// Printed on the body: text centred on x with its cap height from y. light picks the name colour,
// otherwise the accent.
struct SiboPrint { const char* text; float x, y, size; bool light; };
struct SiboArtData {
    std::vector<SiboKeyArt> keys;
    std::vector<SiboPrint> prints;
    SiboArt art{};
};
SDL_Rect siboCentred(float cx, float cy, float w, float h) {
    return {int(std::lround(cx-w*0.5f)),int(std::lround(cy-h*0.5f)),int(std::lround(w)),int(std::lround(h))};
}

struct SiboApps { SiboApp app; const char* name; const char* legend; const char* tooltip; };
std::vector<SiboApps> siboApps(SiboVariant variant) {
    using A=SiboApp;
    switch(variant) {
        case SiboVariant::pocketBook2:
            return {{A::desktop,"desktop","Desktop",""},{A::cards,"cards","Cards",""},{A::write,"write","Write",""},
                    {A::schedule,"schedule","Schedule",""},{A::time,"time","Time",""},{A::world,"world","World",""},
                    {A::calc,"calc","Calc",""},{A::abacus,"abacus","Abacus",""}};
        case SiboVariant::pocketBook1:
            return {{A::desktop,"desktop","Desktop",""},{A::cards,"cards","Cards",""},{A::write,"write","Write",""},
                    {A::abacus,"abacus","Abacus",""},{A::time,"time","Time",""},{A::calc,"calc","Calc",""},
                    {A::key1,"key1","Key1","Key 1"},{A::key2,"key2","Key2","Key 2"}};
        case SiboVariant::workabout: case SiboVariant::workaboutMx: case SiboVariant::workaboutLaser: return {};
        default: break;
    }
    std::vector<SiboApps> apps{{A::system,"system","System",""},{A::data,"data","Data",""},{A::word,"word","Word",""},
                               {A::agenda,"agenda","Agenda",""},{A::time,"time","Time",""},{A::world,"world","World",""},
                               {A::calc,"calc","Calc",""},{A::sheet,"sheet","Sheet",""}};
    if(variant==SiboVariant::series3c || variant==SiboVariant::series3mx)apps.push_back({A::jotter,"jotter","Jotter",""});
    return apps;
}

class SiboBuilder {
  public:
    explicit SiboBuilder(SiboVariant variant) : variant(variant) {}
    void key(const char* name, SDL_Rect b, const char* legend, const char* upper="", const char* above="",
             SiboMark mark=SiboMark::none, SiboCap cap=SiboCap::pale, const char* tooltip="", SDL_Rect lower={0,0,0,0}) {
        int column,row;
        siboMatrix(variant,name,column,row);
        data.keys.push_back({name,b,lower,legend,upper,above,mark,SiboApp::none,cap,column,row,tooltip});
    }
    void app(const SiboApps& a, SDL_Rect b) {
        int column,row;
        siboMatrix(variant,a.name,column,row);
        data.keys.push_back({a.name,b,{0,0,0,0},a.legend,"","",SiboMark::app,a.app,SiboCap::pale,column,row,a.tooltip});
    }
    void print(const char* text, float x, float y, float size, bool light=false) {data.prints.push_back({text,x,y,size,light});}
    const char* brand() const {return siboAcorn(variant) ? "acorn" : "psion";}
    const char* brandTip() const {return siboAcorn(variant) ? "Acorn key" : "Psion key";}
    SiboVariant variant;
    SiboArtData data;
};

// The Series 3a and Series 3 keyboard half: the application strip along the hinge and five rows
// 44 units apart, keys 33x35 with gaps as in the photos. Legends are the English 3a's (the Series
// 3 and the Pocket Books print the same), with Caps Lock in place of the 3a's diamond on the
// Series 3 and Pocket Book.
void siboClamshellKeys(SiboBuilder& k) {
    const auto& g=siboGeometry(k.variant);
    const auto apps=siboApps(k.variant);
    for(size_t i=0;i<apps.size();++i)k.app(apps[i],{88+57*int(i),g.hinge+6,55,34});
    const float row[]={355,399,443,487,531};
    const float h=35;
    auto at=[&](float cx,int r,float width=33) {return siboCentred(cx,row[r],width,h);};
    k.key("esc",at(37,0),"Esc","","ON");
    const char* digits[][3]={{"1","!","OFF"},{"2","\"","#"},{"3","\xc2\xa3","\\"},{"4","$","~"},{"5","%","'"},
                             {"6","^","@"},{"7","&","{"},{"8","?","}"},{"9","(","["},{"0",")","]"}};
    for(int i=0;i<10;++i)k.key(digits[i][0],at(80+44*i,0),digits[i][0],digits[i][1],digits[i][2]);
    k.key("plus",at(520,0),"+","=");
    k.key("delete",{544,338,72,35},"Delete","","",SiboMark::del);
    k.key("tab",{22,382,56,35},"Tab");
    const char* top="qwertyuiop";
    for(int i=0;i<10;++i) {
        static const char* upper[]={"Q","W","E","R","T","Y","U","I","O","P"};
        k.key(std::array<const char*,10>{"q","w","e","r","t","y","u","i","o","p"}[i],at(104+44*i,1),upper[i]);
    }
    (void)top;
    k.key("minus",at(544,1),"-","_");
    k.key("enter",{574,382,44,40},"Enter","","",SiboMark::enter,SiboCap::pale,"",{574,422,44,38});
    k.key("control",{20,426,68,35},"Control");
    {
        static const char* names[]={"a","s","d","f","g","h","j","k","l"};
        static const char* caps[]={"A","S","D","F","G","H","J","K","L"};
        for(int i=0;i<9;++i)k.key(names[i],at(116+44*i,2),caps[i]);
    }
    k.key("colon",at(512,2),"*",":");
    k.key("slash",at(556,2),"/",";");
    k.key("shiftLeft",{20,470,90,35},"Shift");
    {
        static const char* names[]={"z","x","c","v","b","n","m"};
        static const char* caps[]={"Z","X","C","V","B","N","M"};
        for(int i=0;i<7;++i)k.key(names[i],at(140+44*i,3),caps[i]);
    }
    k.key("comma",at(448,3),",","<");
    k.key("period",at(492,3),".",">");
    k.print("- Contrast +",470,row[3]-h*0.5f-6.6f,0.66f);
    k.key("up",at(536,3),"","","Pg Up",SiboMark::up,SiboCap::pale,"Up");
    k.key("shiftRight",{562,470,56,35},"Shift");
    k.key(k.brand(),{42,514,67,35},"","","",SiboMark::brand,SiboCap::pale,k.brandTip());
    k.key("menu",at(140,4,34),"Menu");
    if(siboFamily(k.variant)==SiboFamily::series3)k.key("capsLock",at(184,4),"Lock","Caps");
    else k.key("diamond",at(184,4),"","","Caps",SiboMark::diamond,SiboCap::pale,"Diamond");
    k.key("space",{212,514,216,35},"","","",SiboMark::none,SiboCap::pale,"Space");
    // The 3mx prints Backlight under the space bar.
    if(k.variant==SiboVariant::series3mx)k.print("Backlight",320,553,0.6f);
    k.key("help",at(452,4),"Help","",siboAcorn(k.variant) ? "" : "Dial");
    k.key("left",at(496,4),"","","Home",SiboMark::left,SiboCap::pale,"Left");
    k.key("down",at(540,4),"","","Pg Dn",SiboMark::down,SiboCap::pale,"Down");
    k.key("right",at(584,4),"","","End",SiboMark::right,SiboCap::pale,"Right");
    // The command keys are a shade darker than the letters.
    static const char* grey[]={"esc","delete","tab","enter","control","shiftLeft","shiftRight","psion","acorn",
                               "menu","diamond","capsLock","space","help","up","down","left","right"};
    for(auto& key:k.data.keys)
        for(const char* g:grey)
            // The Pocket Book II's space bar is as light as the letters.
            if(std::strcmp(key.name,g)==0 && !(k.variant==SiboVariant::pocketBook2 && std::strcmp(g,"space")==0))key.cap=SiboCap::grey;
}

// The Siena: the keypad right of the LCD on the lid; on the keyboard half the application keys
// between Esc and Del, then four rows with the Fn symbols printed over the letters.
void siboSienaKeys(SiboBuilder& k) {
    const auto& g=siboGeometry(k.variant);
    const auto apps=siboApps(k.variant);
    for(size_t i=0;i<apps.size();++i)k.app(apps[i],{124+58*int(i),g.hinge+6,56,44});
    // Keypad: four columns and the On/CE, Off and infrared column, rows 37 units apart.
    const float px[]={446,492,539,587,641},py[]={127,164,201,238};
    auto pad=[&](int c,int r) {return siboCentred(px[c],py[r],42,27);};
    k.key("pad7",pad(0,0),"7","","",SiboMark::none,SiboCap::mid);k.key("pad8",pad(1,0),"8","","",SiboMark::none,SiboCap::mid);k.key("pad9",pad(2,0),"9","","",SiboMark::none,SiboCap::mid);
    k.key("padDivide",pad(3,0),"\xc3\xb7","","",SiboMark::none,SiboCap::pale,"Divide");
    k.key("onClear",pad(4,0),"On/CE","","",SiboMark::none,SiboCap::red);
    k.key("pad4",pad(0,1),"4","","",SiboMark::none,SiboCap::mid);k.key("pad5",pad(1,1),"5","","",SiboMark::none,SiboCap::mid);k.key("pad6",pad(2,1),"6","","",SiboMark::none,SiboCap::mid);
    k.key("padTimes",pad(3,1),"\xc3\x97","","",SiboMark::none,SiboCap::pale,"Times");
    k.key("off",pad(4,1),"Off","","",SiboMark::none,SiboCap::red);
    k.key("pad1",pad(0,2),"1","","M in",SiboMark::none,SiboCap::mid);k.key("pad2",pad(1,2),"2","","MR",SiboMark::none,SiboCap::mid);k.key("pad3",pad(2,2),"3","","MC",SiboMark::none,SiboCap::mid);
    k.key("padMinus",pad(3,2),"-","","M-",SiboMark::none,SiboCap::pale,"Minus");
    k.key("irSend",pad(4,2),"","","",SiboMark::infrared,SiboCap::pale,"Infrared send");
    k.key("pad0",pad(0,3),"0","","",SiboMark::none,SiboCap::mid);k.key("padPoint",pad(1,3),".","","+/-",SiboMark::none,SiboCap::pale,"Point");
    k.key("padEquals",pad(2,3),"=","","%",SiboMark::none,SiboCap::pale,"Equals");
    k.key("padPlus",pad(3,3),"+","","M+",SiboMark::none,SiboCap::pale,"Plus");
    k.key("irReceive",pad(4,3),"","","",SiboMark::infrared,SiboCap::pale,"Infrared receive");
    k.print("IR",px[4],py[2]+15.5f,0.6f,true);
    // Keyboard rows 46 units apart from the hinge.
    const float y0=float(g.hinge);
    const float row[]={y0+32,y0+78,y0+124,y0+170,y0+216};
    const float h=35,pitch=45.5f;
    auto at=[&](float cx,int r,float width=33) {return siboCentred(cx+9,row[r],width,h);};
    const SiboCap M=SiboCap::mid;
    k.key("esc",at(51,0,36),"Esc","","",SiboMark::none,M);
    k.key("delete",at(605,0,38),"Del","","",SiboMark::del,M);
    k.key("tab",at(57,1,42),"Tab","","",SiboMark::none,M);
    {
        static const char* names[]={"q","w","e","r","t","y","u","i","o","p"};
        static const char* caps[]={"Q","W","E","R","T","Y","U","I","O","P"};
        static const char* fn[]={"!","\"","\xc2\xa3","$","%","^","&","*","(",")"};
        for(int i=0;i<10;++i)k.key(names[i],at(110+pitch*i,1),caps[i],"",fn[i]);
    }
    k.key("minus",at(110+pitch*10,1),"-","_","",SiboMark::none,M);
    {
        const SDL_Rect top=at(608,1,52);
        k.key("enter",{top.x,top.y,top.w,40},"Enter","","",SiboMark::enter,M,"",{top.x,top.y+40,top.w,int(row[2]+h*0.5f)-(top.y+40)});
    }
    k.key("control",at(58,2,56),"Control","","",SiboMark::none,M);
    {
        static const char* names[]={"a","s","d","f","g","h","j","k","l"};
        static const char* caps[]={"A","S","D","F","G","H","J","K","L"};
        static const char* fn[]={"#","\\","/","~","@","{","}","[","]"};
        for(int i=0;i<9;++i)k.key(names[i],at(118+pitch*i,2),caps[i],"",fn[i]);
    }
    k.key("semicolon",at(118+pitch*9,2),";",":","",SiboMark::none,M);
    k.key("slash",at(118+pitch*10,2),"/","?","",SiboMark::none,M);
    k.key("shiftLeft",at(63,3,66),"Shift","","",SiboMark::none,M);
    {
        static const char* names[]={"z","x","c","v","b","n","m"};
        static const char* caps[]={"Z","X","C","V","B","N","M"};
        for(int i=0;i<7;++i)k.key(names[i],at(128+pitch*i,3),caps[i]);
    }
    k.key("comma",at(128+pitch*7,3),",","<","",SiboMark::none,M);
    k.key("period",at(128+pitch*8,3),".",">","",SiboMark::none,M);
    k.print("- Contrast +",128+pitch*7.5f+9,row[3]-h*0.5f-6.6f,0.66f);
    k.key("up",at(128+pitch*9,3),"","","Pg Up",SiboMark::up,M,"Up");
    k.key("shiftRight",at(603,3,80),"Shift","","",SiboMark::none,M);
    k.key("psion",at(56,4,56),"","","",SiboMark::brand,M,"Psion key");
    k.key("fn",at(112,4,34),"Fn","","",SiboMark::none,M);
    k.key("menu",at(160,4,34),"Menu","","Info",SiboMark::none,M);
    k.key("diamond",at(206,4,34),"","","Caps",SiboMark::diamond,M,"Diamond");
    k.key("space",at(320,4,180),"","","",SiboMark::none,SiboCap::pale,"Space");
    k.key("help",at(437,4,36),"Help","","",SiboMark::none,M);
    k.key("left",at(483,4),"","","Home",SiboMark::left,M,"Left");
    k.key("down",at(128+pitch*9,4),"","","Pg Dn",SiboMark::down,M,"Down");
    k.key("right",at(574,4),"","","End",SiboMark::right,M,"Right");
}

// The Workabout: two rows of control keys on the dark bezel under the LCD, the number pad, then
// the letters in alphabetical order on black caps with Shift, Psion, Ctrl and Space.
void siboWorkaboutKeys(SiboBuilder& k) {
    const SiboCap B=SiboCap::bright,P=SiboCap::pale,D=SiboCap::dark;
    k.key("onEsc",{61,197,62,30},"On/Esc","","",SiboMark::none,B);
    k.key("tab",{139,197,42,30},"Tab","","",SiboMark::none,P);
    k.key("up",{197,197,42,30},"","","",SiboMark::up,B,"Up");
    k.key("menu",{253,197,44,30},"Menu","","",SiboMark::none,P);
    k.key("contrast",{311,197,30,30},"","","",SiboMark::contrast,P,"Contrast");
    k.key("backlight",{347,197,30,30},"","","",SiboMark::backlight,P,"Backlight");
    k.key("off",{81,235,46,30},"Off","","",SiboMark::none,P);
    k.key("left",{139,235,46,30},"","","",SiboMark::left,B,"Left");
    k.key("down",{197,235,46,30},"","","",SiboMark::down,B,"Down");
    k.key("right",{257,235,46,30},"","","",SiboMark::right,B,"Right");
    k.key("delete",{313,235,46,30},"Del","","",SiboMark::del,P);
    const float nx[]={121,181,240,299},ny[]={302,347,392,437};
    struct Pad { const char* name; const char* legend; const char* upper; };
    const Pad pad[4][4]={{{"7","7","&"},{"8","8","("},{"9","9",")"},{"colon","*",":"}},
                         {{"4","4","$"},{"5","5","%"},{"6","6","^"},{"minus","-","_"}},
                         {{"1","1","!"},{"2","2","\""},{"3","3","\xc2\xa3"},{"plus","+","="}},
                         {{"0","0",";"},{"period",".",","},{"slash","/","?"},{"enter","Enter",""}}};
    const Pad laserPad[4][4]={{{"7","7","&"},{"8","8","("},{"9","9",")"},{"slash","/","*"}},
                              {{"4","4","$"},{"5","5","%"},{"6","6","^"},{"minus","-","+"}},
                              {{"1","1","!"},{"2","2","\""},{"3","3","\xc2\xa3"},{"period",".",","}},
                              {{"0","0",";"},{"scanLeft","Scan",""},{"scanRight","Scan",""},{"enter","Enter",""}}};
    const bool laser=k.variant==SiboVariant::workaboutLaser;
    for(int r=0;r<4;++r)for(int c=0;c<4;++c) {
        const auto& p=laser ? laserPad[r][c] : pad[r][c];
        const bool enter=r==3 && c==3;
        k.key(p.name,siboCentred(nx[c],ny[r],52,40),p.legend,p.upper,"",SiboMark::none,enter || (laser && r==3 && (c==1 || c==2)) ? B : P);
    }
    const float ax[]={77,130,184,237,290,343},ay[]={480,525,570,615,660,706};
    const char* letters="abcdefghijklmnopqrstuvwxyz";
    static const char* names[]={"a","b","c","d","e","f","g","h","i","j","k","l","m","n","o","p","q","r","s","t","u","v","w","x","y","z"};
    static const char* caps[]={"A","B","C","D","E","F","G","H","I","J","K","L","M","N","O","P","Q","R","S","T","U","V","W","X","Y","Z"};
    for(int i=0;i<26;++i) {
        const int r=i/6,c=i<24 ? i%6 : 2+(i-24);
        k.key(names[i],siboCentred(ax[c],ay[r],46,38),caps[i],"","",SiboMark::none,D);
    }
    (void)letters;
    k.key("shift",siboCentred((ax[0]+ax[1])*0.5f,ay[4],98,38),"Shift","","",SiboMark::none,P);
    k.key("psion",siboCentred((ax[0]+ax[1])*0.5f,ay[5],98,38),"","","",SiboMark::brand,P,"Psion key");
    k.key("control",siboCentred(ax[2],ay[5],40,38),"Ctrl","","",SiboMark::none,P);
    k.key("space",siboCentred(ax[3],ay[5],46,38),"Space","","",SiboMark::none,D);
}

const SiboArtData& siboArtData(SiboVariant variant) {
    static const auto all=[] {
        std::array<SiboArtData,std::size(siboVariants)> data;
        for(size_t i=0;i<data.size();++i) {
            SiboBuilder k(siboVariants[i]);
            switch(siboFamily(k.variant)) {
                case SiboFamily::siena: siboSienaKeys(k);break;
                case SiboFamily::workabout: siboWorkaboutKeys(k);break;
                default: siboClamshellKeys(k);break;
            }
            data[i]=std::move(k.data);
            data[i].art={data[i].keys.data(),data[i].keys.size()};
        }
        return data;
    }();
    for(size_t i=0;i<all.size();++i)if(siboVariants[i]==variant)return all[i];
    return all[0];
}

// Bodies and print colours. 3a dark charcoal, 3c matte dark grey, 3mx a dark face inside a silver
// shell, the Series 3 a lighter slate, the Pocket Books dark grey with Acorn's green legends, the
// Siena charcoal with red legends, the Workabout blue-grey and the Workabout MX light grey.
struct SiboLook {
    Rgb lidTop, lidBottom, baseTop, baseBottom, accent, names;
    bool silverRim;
};
SiboLook siboLook(SiboVariant variant) {
    const Rgb orange{236,150,46},green{102,190,112},white{224,226,230};
    switch(variant) {
        case SiboVariant::series3a: return {{68,70,78},{52,54,62},{66,68,76},{46,48,56},orange,white,false};
        case SiboVariant::pocketBook2: return {{62,66,76},{50,54,63},{58,64,74},{44,49,58},{92,188,128},white,false};
        case SiboVariant::series3c: return {{56,57,60},{43,44,47},{54,55,58},{37,38,41},orange,white,false};
        case SiboVariant::series3mx: return {{62,64,70},{48,50,56},{60,62,68},{44,46,52},orange,white,true};
        case SiboVariant::series3: return {{78,80,88},{60,62,70},{76,78,86},{56,58,66},orange,white,false};
        case SiboVariant::pocketBook1: return {{70,72,76},{52,54,58},{68,70,74},{48,50,54},green,white,false};
        case SiboVariant::siena: return {{58,59,62},{44,45,48},{56,57,60},{40,41,44},{226,92,62},{238,238,240},false};
        case SiboVariant::workaboutLaser: case SiboVariant::workabout: return {{150,160,176},{126,136,152},{150,160,176},{120,130,146},orange,white,false};
        case SiboVariant::workaboutMx: return {{182,185,190},{156,159,164},{182,185,190},{150,153,158},orange,white,false};
    }
    return {};
}
RevoKeyLook siboKeyLook(SiboVariant variant, SiboCap cap) {
    const bool siena=variant==SiboVariant::siena;
    switch(cap) {
        case SiboCap::pale:
            if(siena)return {1,{196,198,204},{108,110,116},{200,202,207},{180,182,188},{36,38,44},{64,66,72}};
            return {1,{216,218,224},{124,126,134},{228,229,232},{210,211,215},{38,40,46},{70,72,80}};
        case SiboCap::grey:
            // The Pocket Book II's command keys are a clearly darker slate than its letters.
            if(variant==SiboVariant::pocketBook2)return {1,{156,164,176},{72,78,90},{140,148,160},{120,128,140},{26,28,34},{48,52,60}};
            return {1,{184,186,192},{104,106,114},{194,196,201},{172,174,180},{40,42,48},{66,68,76}};
        case SiboCap::mid: return {1,{150,152,158},{66,68,74},{138,140,146},{118,120,126},{246,246,248},{226,226,230}};
        case SiboCap::dark: return {1,{78,78,82},{12,12,14},{46,46,50},{30,30,33},{246,246,248},{210,210,214}};
        case SiboCap::bright:
            if(variant==SiboVariant::workaboutMx)return {1,{252,186,88},{158,90,16},{246,164,54},{230,142,36},{44,32,20},{44,32,20}};
            return {1,{252,216,92},{166,126,18},{248,202,58},{234,182,38},{44,36,20},{44,36,20}};
        case SiboCap::red: return {1,{228,98,86},{118,26,20},{210,64,52},{188,46,38},{252,244,240},{252,244,240}};
    }
    return {};
}

// The glyphs drawn on caps, about 12 units across, centred. The brand keys get original marks:
// an open ring round a dot for Psion, a leaf for Acorn.
float siboGlyph(const SiboKeyArt& key, bool acorn, float x, float y) {
    switch(key.mark) {
        case SiboMark::brand: {
            if(acorn) {
                const float leaf=std::max(std::hypot(x-2.5f,y-2.5f),std::hypot(x+2.5f,y+2.5f))-6;
                float d=std::fabs(leaf)-0.6f;
                d=std::min(d,segment(x,y,-3.4f,3.4f,-5.6f,5.6f)-0.6f);
                return std::min(d,segment(x,y,-3,3,2.6f,-2.6f)-0.4f);
            }
            return std::min(arc(x,y,0,0,5,degrees(-30),degrees(250))-0.7f,std::hypot(x,y)-1.5f);
        }
        case SiboMark::diamond: return polygon<4>(x,y,{{{0,-4.6f},{4.6f,0},{0,4.6f},{-4.6f,0}}});
        case SiboMark::infrared: {
            // A dot and three arcs: beaming up for send, arriving down for receive.
            const float v=std::strcmp(key.name,"irReceive")==0 ? -y : y;
            float d=std::hypot(x,v-4)-1.3f;
            for(float r:{3.4f,5.8f,8.2f})d=std::min(d,arc(x,v,0,4,r,degrees(-135),degrees(-45))-0.55f);
            return d;
        }
        case SiboMark::contrast: {
            const float r=std::hypot(x,y);
            return std::min(std::fabs(r-5)-0.6f,std::max(r-5,x));
        }
        case SiboMark::backlight: return revoIcon(RevoMark::backlight,x/0.6f,y/0.6f)*0.6f;
        default: return 1e9f;
    }
}

void paintSiboKey(Canvas& canvas, const SiboKeyArt& key, bool held, RevoKeyLook look, bool acorn) {
    // The Siena's keypad keys are smaller.
    if(key.bounds.h<30)look.scale=0.8f;
    RevoKeyArt r{key.name,RevoPart::keyboard,key.bounds,key.lower,"","","",RevoMark::none,key.row,key.column};
    switch(key.mark) {
        case SiboMark::enter: r.mark=RevoMark::enter;r.legend=key.legend;break;
        case SiboMark::del: r.mark=RevoMark::del;r.legend=key.legend;break;
        case SiboMark::up: r.mark=RevoMark::up;break;
        case SiboMark::down: r.mark=RevoMark::down;break;
        case SiboMark::left: r.mark=RevoMark::left;break;
        case SiboMark::right: r.mark=RevoMark::right;break;
        case SiboMark::none: r.legend=key.legend;r.upper=key.upper;break;
        default: break;
    }
    paintRevoKey(canvas,r,held,look);
    if(key.mark==SiboMark::brand || key.mark==SiboMark::diamond || key.mark==SiboMark::infrared ||
       key.mark==SiboMark::contrast || key.mark==SiboMark::backlight) {
        const float s=look.scale,sink=held ? s : 0;
        const SDL_Rect& b=key.bounds;
        const float cx=b.x+b.w*0.5f,cy=b.y+b.h*0.5f+sink-0.5f;
        const Rgb ink=held ? revoGlow : look.ink;
        canvas.paint(cx-13*s,cy-11*s,cx+13*s,cy+11*s,[&](float x,float y) {
            return canvas.edge(siboGlyph(key,acorn,(x-cx)/s,(y-cy)/s)*s);
        },[&](float,float,Rgb) {return ink;});
    }
}

// Application icons, about 22 units across, centred. Most share the Revo's line icons.
float siboAppIcon(SiboApp app, float x, float y) {
    const float line=0.85f;
    switch(app) {
        case SiboApp::system: case SiboApp::desktop: return revoIcon(RevoMark::desktop,x,y);
        case SiboApp::data: return revoIcon(RevoMark::data,x,y);
        case SiboApp::cards: return revoIcon(RevoMark::contacts,x,y);
        case SiboApp::word: case SiboApp::write: return revoIcon(RevoMark::word,x,y);
        case SiboApp::agenda: case SiboApp::schedule: return revoIcon(RevoMark::agenda,x,y);
        case SiboApp::world: return revoIcon(RevoMark::internet,x,y);
        case SiboApp::calc: return revoIcon(RevoMark::calc,x,y);
        case SiboApp::sheet: return revoIcon(RevoMark::sheet,x,y);
        case SiboApp::jotter: return revoIcon(RevoMark::jotter,x,y);
        case SiboApp::time: {
            // A clock face with four marks and its hands at ten past ten.
            float d=std::fabs(std::hypot(x,y)-8.5f)-line;
            for(int i=0;i<4;++i) {
                const float a=degrees(90.f*i);
                d=std::min(d,segment(x,y,std::cos(a)*5.8f,std::sin(a)*5.8f,std::cos(a)*7.2f,std::sin(a)*7.2f)-0.55f);
            }
            return std::min({d,segment(x,y,0,0,-3.6f,-2.4f)-0.9f,segment(x,y,0,0,3.4f,-5)-0.7f});
        }
        case SiboApp::abacus: {
            // A frame with three rods of beads.
            float d=std::fabs(box(x,y,-10,-8,10,8))-line;
            for(float r:{-4.f,0.f,4.f})d=std::min(d,segment(x,y,-10,r,10,r)-0.4f);
            const float beads[][2]={{-6.6f,-4},{-3.6f,-4},{5.6f,-4},{-6.6f,0},{2.6f,0},{5.6f,0},{-6.6f,4},{-3.6f,4},{-0.6f,4},{5.6f,4}};
            for(const auto& b:beads)d=std::min(d,std::hypot((x-b[0])*0.8f,y-b[1])-1.5f);
            return d;
        }
        case SiboApp::key1: case SiboApp::key2: {
            // A rounded tile with its number.
            const float tile=std::fabs(deviceRoundedDistance(SDL_Rect{-8,-9,16,18},3,x,y))-line;
            return std::min(tile,revoTextDistance(app==SiboApp::key1 ? "1" : "2",x,y+5,1.6f)-0.75f);
        }
        default: return 1e9f;
    }
}

// A body part as a rounded panel shaded top to bottom; corners top above mid height, bottom below.
void paintSiboPanel(Canvas& canvas, const SDL_Rect& r, float top, float bottom, Rgb from, Rgb to) {
    const float mid=r.y+r.h*0.5f;
    canvas.paint(r.x,r.y,r.x+r.w,r.y+r.h,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(r,y<mid ? top : bottom,x,y));
    },[&](float x,float y,Rgb) {
        const float t=clamp01((y-r.y)/r.h),side=std::fabs(x-r.x-r.w*0.5f)/(r.w*0.5f);
        return mix(from,to,t)*(1-0.10f*side*side)+Rgb{3,3,3}*speckle(x*0.6f,y*0.6f);
    });
}

// The LCD window: a dark rim, the glass round the pixels and the blank LCD the guest covers.
void paintSiboWindow(Canvas& canvas, const SiboGeometry& g) {
    const SDL_Rect& o=g.opening;
    const SDL_Rect rim{o.x-3,o.y-3,o.w+6,o.h+6};
    canvas.paint(rim.x-1,rim.y-1,rim.x+rim.w+1,rim.y+rim.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(rim,4,x,y));
    },[](float,float,Rgb) {return Rgb{16,17,20};});
    canvas.paint(o.x,o.y,o.x+o.w,o.y+o.h,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(o,2,x,y));},
                 [&](float,float y,Rgb) {return mix(Rgb{156,166,152},Rgb{140,150,138},clamp01((y-o.y)/o.h));});
    const SDL_Rect& l=g.lcd;
    canvas.paint(l.x,l.y,l.x+l.w,l.y+l.h,[](float,float) {return 1.f;},[](float,float,Rgb) {return Rgb{178,186,170};});
}

void paintSiboText(Canvas& canvas, const char* text, float cx, float top, float size, Rgb colour) {
    paintRevoText(canvas,text,cx,top,size,colour);
}

// The application keys: the clamshells' strip along the hinge with the names printed on the lid
// above it; the Siena's printed band with each name over its icon. A held key lights up.
void paintSiboApps(Canvas& canvas, SiboVariant variant, const SiboArt& art, const SiboKeysHeld& held, const SiboLook& look) {
    const SDL_Rect strip=siboAppStrip(variant);
    if(strip.w<=0)return;
    const bool siena=siboFamily(variant)==SiboFamily::siena;
    canvas.paint(strip.x-1,strip.y-1,strip.x+strip.w+1,strip.y+strip.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(strip,siena ? 8 : 4,x,y));
    },[&](float,float y,Rgb) {
        return siena ? mix(Rgb{36,37,40},Rgb{30,31,34},clamp01((y-strip.y)/strip.h))
                     : mix(Rgb{18,19,22},Rgb{28,29,33},clamp01((y-strip.y)/strip.h));
    });
    // A light lip along the strip's lower edge.
    canvas.paint(strip.x,strip.y+strip.h-2,strip.x+strip.w,strip.y+strip.h+1,[&](float x,float y) {
        return canvas.edge(std::fabs(y-(strip.y+strip.h-0.5f))-0.5f)*clamp01(std::min(x-strip.x,strip.x+strip.w-x)/6)*0.5f;
    },[](float,float,Rgb) {return Rgb{120,124,132};});
    const auto& g=siboGeometry(variant);
    for(size_t i=0;i<art.count;++i) {
        const auto& k=art.keys[i];
        if(k.app==SiboApp::none)continue;
        const bool down=held.Held(i);
        const SDL_Rect& b=k.bounds;
        const float cx=b.x+b.w*0.5f;
        if(down)
            canvas.paint(b.x,b.y,b.x+b.w,b.y+b.h,[&](float x,float y) {
                return canvas.edge(deviceRoundedDistance(SDL_Rect{b.x+2,b.y+1,b.w-4,b.h-2},4,x,y))*0.9f;
            },[](float,float,Rgb) {return Rgb{70,72,78};});
        else if(!siena && i>0 && art.keys[i-1].app!=SiboApp::none)
            // Thin separators between the strip's keys.
            canvas.paint(b.x-1,b.y+4,b.x+1,b.y+b.h-4,[&](float x,float) {return canvas.edge(std::fabs(x-b.x)-0.35f)*0.8f;},
                         [](float,float,Rgb) {return Rgb{52,54,60};});
        const Rgb ink=down ? revoGlow : Rgb{206,210,212};
        const float iy=siena ? b.y+30.f : b.y+b.h*0.5f,s=siena ? 0.82f : 1.15f;
        canvas.paint(cx-16,iy-15,cx+16,iy+15,[&](float x,float y) {
            return canvas.edge(siboAppIcon(k.app,(x-cx)/s,(y-iy)/s)*s);
        },[&](float,float,Rgb) {return ink;});
        if(siena)paintSiboText(canvas,k.legend,cx,b.y+4,0.95f,down ? revoGlow : look.names);
        else paintSiboText(canvas,k.legend,cx,float(g.hinge)-21,1.15f,look.names);
    }
}

void paintSiboHinge(Canvas& canvas, const SiboGeometry& g, Rgb body) {
    const float W=g.width,y=g.hinge;
    canvas.paint(0,y-4,W,y+4,[&](float,float yy) {return clamp01(1-std::fabs(yy-y)/2.5f)*0.8f;},
                 [](float,float,Rgb) {return Rgb{8,8,10};});
    // The hinge knuckles at each end, with fine ridges.
    for(const float x0:{14.f,W-66}) {
        const SDL_Rect k{int(x0),int(y)-7,52,14};
        canvas.paint(k.x-1,k.y-1,k.x+k.w+1,k.y+k.h+1,[&](float x,float yy) {return canvas.edge(deviceRoundedDistance(k,6,x,yy));},
                     [&](float x,float yy,Rgb) {
            const float t=clamp01((yy-k.y)/k.h);
            const float ridge=0.5f+0.5f*std::cos((x-k.x)*1.6f);
            return mix(body*1.25f,body*0.55f,t)*(0.9f+0.1f*ridge);
        });
    }
}

void paintSiboPrints(Canvas& canvas, SiboVariant variant, const SiboArtData& data, const SiboLook& look, bool keyboard) {
    if(!keyboard)return;
    for(const auto& k:data.keys) {
        if(!*k.above)continue;
        const bool small=k.bounds.h<30;
        const float size=small ? 0.56f : 0.68f;
        paintSiboText(canvas,k.above,k.bounds.x+k.bounds.w*0.5f,k.bounds.y-(small ? 4.6f : 6.4f),size,look.accent);
    }
    for(const auto& p:data.prints)paintSiboText(canvas,p.text,p.x,p.y,p.size,p.light ? look.names : look.accent);
    // An accent arc over the brand key on the clamshells and over Fn on the Siena.
    const char* arcKey=siboFamily(variant)==SiboFamily::siena ? "fn" : siboFamily(variant)==SiboFamily::workabout ? "" : siboAcorn(variant) ? "acorn" : "psion";
    for(const auto& k:data.keys) {
        if(std::strcmp(k.name,arcKey)!=0)continue;
        const float cx=k.bounds.x+k.bounds.w*0.5f,r=k.bounds.w*1.4f,cy=k.bounds.y-3.5f+r;
        const float half=std::asin(std::min(1.f,k.bounds.w*0.42f/r));
        canvas.paint(k.bounds.x-2,k.bounds.y-7,k.bounds.x+k.bounds.w+2,k.bounds.y,[&](float x,float y) {
            return canvas.edge(arc(x,y,cx,cy,r,degrees(-90)-half,degrees(-90)+half)-0.6f);
        },[&](float,float,Rgb) {return look.accent;});
    }
}

void paintSiboClamshell(Canvas& canvas, SiboVariant variant, const SiboArtData& data, const SiboKeysHeld& held, bool keyboard) {
    const auto& g=siboGeometry(variant);
    const SiboLook look=siboLook(variant);
    const SDL_Rect lid{0,0,g.width,g.hinge},base{0,g.hinge,g.width,g.height-g.hinge};
    if(look.silverRim) {
        // The 3mx's silver shell shows round the dark faces.
        paintSiboPanel(canvas,lid,18,5,Rgb{196,198,204},Rgb{164,166,172});
        paintSiboPanel(canvas,base,5,20,Rgb{188,190,196},Rgb{150,152,158});
        paintSiboPanel(canvas,{5,5,lid.w-10,lid.h-8},14,3,look.lidTop,look.lidBottom);
        paintSiboPanel(canvas,{5,base.y+3,base.w-10,base.h-8},3,16,look.baseTop,look.baseBottom);
    } else {
        paintSiboPanel(canvas,lid,18,5,look.lidTop,look.lidBottom);
        paintSiboPanel(canvas,base,5,20,look.baseTop,look.baseBottom);
    }
    // A plain badge plate where the Psion models carry their name; none on the Acorns.
    if(!siboAcorn(variant)) {
        const SDL_Rect plate=siboFamily(variant)==SiboFamily::series3 ? SDL_Rect{26,46,76,22} : SDL_Rect{48,14,66,26};
        canvas.paint(plate.x-1,plate.y-1,plate.x+plate.w+1,plate.y+plate.h+1,[&](float x,float y) {
            return canvas.edge(deviceRoundedDistance(plate,2,x,y));
        },[&](float,float y,Rgb) {return mix(look.lidTop*1.5f,look.lidTop*1.15f,clamp01((y-plate.y)/plate.h));});
    }
    paintSiboWindow(canvas,g);
    paintSiboHinge(canvas,g,look.baseTop);
    paintSiboApps(canvas,variant,data.art,held,look);
    if(!keyboard)return;
    const bool acorn=siboAcorn(variant);
    for(size_t i=0;i<data.keys.size();++i) {
        const auto& k=data.keys[i];
        if(k.app!=SiboApp::none)continue;
        paintSiboKey(canvas,k,held.Held(i),siboKeyLook(variant,k.cap),acorn);
    }
    paintSiboPrints(canvas,variant,data,look,keyboard);
}

void paintSiboSiena(Canvas& canvas, const SiboArtData& data, const SiboKeysHeld& held, bool keyboard) {
    const SiboVariant variant=SiboVariant::siena;
    const auto& g=siboGeometry(variant);
    const SiboLook look=siboLook(variant);
    paintSiboPanel(canvas,{0,0,g.width,g.hinge},18,5,look.lidTop,look.lidBottom);
    paintSiboPanel(canvas,{0,g.hinge,g.width,g.height-g.hinge},5,26,look.baseTop,look.baseBottom);
    paintSiboWindow(canvas,g);
    paintSiboHinge(canvas,g,look.baseTop);
    paintSiboApps(canvas,variant,data.art,held,look);
    if(!keyboard)return;
    // The keypad's recess and the three grooves left of the LCD.
    const SDL_Rect pad{416,100,252,166};
    canvas.paint(pad.x-1,pad.y-1,pad.x+pad.w+1,pad.y+pad.h+1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(pad,10,x,y));},
                 [&](float,float y,Rgb) {return mix(Rgb{34,35,38},Rgb{42,43,46},clamp01((y-pad.y)/pad.h));});
    for(const float y:{104.f,148.f,192.f})
        canvas.paint(38,y-3,90,y+3,[&](float x,float yy) {return canvas.edge(segment(x,yy,42,y,86,y)-0.9f);},
                     [](float,float,Rgb) {return Rgb{24,24,27};});
    for(size_t i=0;i<data.keys.size();++i) {
        const auto& k=data.keys[i];
        if(k.app!=SiboApp::none)continue;
        paintSiboKey(canvas,k,held.Held(i),siboKeyLook(variant,k.cap),false);
    }
    paintSiboPrints(canvas,variant,data,look,keyboard);
}

// The Workabout's slab: wide at the top round the LCD, a waist for the hand round the keys and the
// connector end at the bottom.
void paintSiboWorkabout(Canvas& canvas, SiboVariant variant, const SiboArtData& data, const SiboKeysHeld& held, bool keyboard) {
    const auto& g=siboGeometry(variant);
    const SiboLook look=siboLook(variant);
    const float W=g.width,H=g.height,cx=W*0.5f;
    auto half=[&](float y) {
        auto step=[](float a,float b,float v) {const float t=clamp01((v-a)/(b-a));return t*t*(3-2*t);};
        return W*0.5f-24*step(300,430,y)+10*step(660,760,y);
    };
    auto body=[&](float x,float y) {
        return std::max(deviceRoundedDistance(SDL_Rect{0,0,int(W),int(H)},34,x,y),std::fabs(x-cx)-half(y));
    };
    canvas.paint(0,0,W,H,[&](float x,float y) {return canvas.edge(body(x,y));},[&](float x,float y,Rgb) {
        const float t=clamp01(y/H),side=std::fabs(x-cx)/half(y);
        return mix(look.lidTop,look.baseBottom,t)*(1-0.16f*side*side*side*side)+Rgb{3,3,3}*speckle(x*0.6f,y*0.6f);
    });
    // The dark bezel round the LCD and the control keys.
    const SDL_Rect bezel{14,14,int(W)-28,272};
    canvas.paint(bezel.x-1,bezel.y-1,bezel.x+bezel.w+1,bezel.y+bezel.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(bezel,26,x,y));
    },[&](float,float y,Rgb) {return mix(Rgb{34,35,39},Rgb{24,25,28},clamp01((y-bezel.y)/bezel.h));});
    paintSiboWindow(canvas,g);
    if(!keyboard)return;
    // The keys sit on a recessed panel between the raised grips.
    const SDL_Rect panel{34,292,int(W)-68,462};
    canvas.paint(panel.x-1,panel.y-1,panel.x+panel.w+1,panel.y+panel.h+1,[&](float x,float y) {
        return canvas.edge(deviceRoundedDistance(panel,22,x,y));
    },[&](float,float y,Rgb) {return mix(look.baseTop*0.9f,look.baseBottom*0.9f,clamp01((y-panel.y)/panel.h));});
    // The connector end: a darker band with the two sockets.
    canvas.paint(30,778,W-30,H,[&](float x,float y) {return canvas.edge(std::max(body(x,y),778-y))*0.5f;},
                 [](float,float,Rgb) {return Rgb{60,64,72};});
    for(const SDL_Rect s:{SDL_Rect{74,806,96,30},SDL_Rect{250,806,96,30}})
        canvas.paint(s.x-1,s.y-1,s.x+s.w+1,s.y+s.h+1,[&](float x,float y) {return canvas.edge(deviceRoundedDistance(s,6,x,y));},
                     [](float,float,Rgb) {return Rgb{22,22,25};});
    for(size_t i=0;i<data.keys.size();++i)paintSiboKey(canvas,data.keys[i],held.Held(i),siboKeyLook(variant,data.keys[i].cap),false);
}

}  // namespace

const SiboArt& siboArt(SiboVariant variant) {return siboArtData(variant).art;}

SDL_Rect siboAppStrip(SiboVariant variant) {
    const size_t n=siboApps(variant).size();
    if(n==0)return {0,0,0,0};
    const auto& g=siboGeometry(variant);
    if(siboFamily(variant)==SiboFamily::siena)return {120,g.hinge+4,int(n)*58+8,48};
    return {84,g.hinge+3,int(n)*57+8,40};
}

void drawSiboControls(SDL_Renderer* renderer, const SiboLayout& layout, const SiboKeysHeld& held) {
    if(layout.body.w<=0 || layout.body.h<=0)return;
    const auto& data=siboArtData(layout.variant);
    // One canvas at window pixels in body units, showing only the shown part.
    Canvas canvas(1,1,float(layout.body.w)/layout.shown.w);
    canvas.w=layout.body.w;canvas.h=layout.body.h;
    canvas.originX=-float(layout.shown.x);canvas.originY=-float(layout.shown.y);
    canvas.pixels.assign(size_t(canvas.w)*canvas.h,Rgb{0,0,0});
    switch(siboFamily(layout.variant)) {
        case SiboFamily::siena: paintSiboSiena(canvas,data,held,layout.keyboard);break;
        case SiboFamily::workabout: paintSiboWorkabout(canvas,layout.variant,data,held,layout.keyboard);break;
        default: paintSiboClamshell(canvas,layout.variant,data,held,layout.keyboard);break;
    }
    if(auto* texture=canvasTexture(renderer,canvas)) {
        SDL_RenderCopy(renderer,texture,nullptr,&layout.body);
        SDL_DestroyTexture(texture);
    }
}
