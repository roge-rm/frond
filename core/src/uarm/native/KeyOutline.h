#pragma once
#include <SDL.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <utility>
#include <vector>

// Curved keys for the button bars. An outline is a few knots measured on a photo of the device, joined by smooth
// curves and mapped to strip units; a field of keys is cut along shared lines, so neighbours follow the same curve
// with an even gap. The painter and the hit test use the same outlines. Everything is worked out once per device.

// A knot of a curve: r under 0 is run through smoothly, anything else is a corner rounded to r strip units.
struct KeyKnot {
    float x, y, r=-1;
};
using KeyCurve=std::vector<KeyKnot>;

struct KeyOutline {
    KeyCurve line;                             // closed, as short straight steps
    float cx=0, cy=0;                          // a point well inside, where a tap is sure to hit
    float x0=1e9f, y0=1e9f, x1=-1e9f, y1=-1e9f;

    KeyOutline()=default;
    KeyOutline(KeyCurve points, float cx, float cy) : line(std::move(points)), cx(cx), cy(cy) {
        for(const auto& p:line) {
            x0=std::min(x0,p.x);y0=std::min(y0,p.y);
            x1=std::max(x1,p.x);y1=std::max(y1,p.y);
        }
    }
    // Signed distance, negative inside.
    float distance(float x, float y) const {
        float best=1e18f;
        bool in=false;
        for(size_t i=0,j=line.size()-1;i<line.size();j=i++) {
            const auto& a=line[j];const auto& b=line[i];
            const float qx=b.x-a.x,qy=b.y-a.y,px=x-a.x,py=y-a.y,n=qx*qx+qy*qy;
            const float t=n>0 ? std::min(1.f,std::max(0.f,(px*qx+py*qy)/n)) : 0;
            best=std::min(best,(px-qx*t)*(px-qx*t)+(py-qy*t)*(py-qy*t));
            if((a.y>y)!=(b.y>y) && x<a.x+(y-a.y)*qx/qy)in=!in;
        }
        return in ? -std::sqrt(best) : std::sqrt(best);
    }
    SDL_Rect bounds() const {
        const int l=int(std::floor(x0)),t=int(std::floor(y0));
        return {l,t,int(std::ceil(x1))-l,int(std::ceil(y1))-t};
    }
};

// Rounds the corners still marked on a curve, each with an arc that meets both sides smoothly. A radius too big
// for its sides is brought down to fit.
inline KeyCurve keyCornersRounded(const KeyCurve& in, bool closed) {
    const int n=int(in.size());
    std::vector<int> corners;
    for(int i=0;i<n;++i)if(in[i].r>0 && (closed || (i>0 && i<n-1)))corners.push_back(i);
    if(corners.empty())return in;
    auto length=[&](int i) {const auto& a=in[i];const auto& b=in[(i+1)%n];return std::hypot(b.x-a.x,b.y-a.y);};
    // The way along the curve to the next corner either side.
    auto reach=[&](int i, int step) {
        float d=0;
        for(int k=i,left=n;left--;) {
            const int next=k+step;
            if(!closed && (next<0 || next>=n))return 2*d;
            const int to=(next+n)%n;
            d+=length(step>0 ? k : to);
            k=to;
            if(in[k].r>=0)break;
        }
        return d;
    };
    auto walk=[&](int i, int step, float d) {
        for(int k=i;;) {
            const int to=(k+step+n)%n;
            const float l=length(step>0 ? k : to);
            if(l>=d && l>0)return KeyKnot{in[k].x+(in[to].x-in[k].x)*d/l,in[k].y+(in[to].y-in[k].y)*d/l};
            d-=l;k=to;
        }
    };
    std::vector<char> gone(n,0);
    std::vector<std::vector<KeyKnot>> arcs(n);
    for(const int i:corners) {
        const float room=0.498f*std::min(reach(i,-1),reach(i,1));
        auto turn=[&](float t) {
            const auto a=walk(i,-1,t),b=walk(i,1,t);
            const float ax=a.x-in[i].x,ay=a.y-in[i].y,bx=b.x-in[i].x,by=b.y-in[i].y;
            return std::acos(std::min(1.f,std::max(-1.f,(ax*bx+ay*by)/(std::hypot(ax,ay)*std::hypot(bx,by)))));
        };
        float t=std::min(room,in[i].r);
        for(int k=0;k<4;++k)t=std::min(room,in[i].r/std::max(0.05f,std::tan(turn(std::max(t,0.01f))*0.5f)));
        if(t<0.05f)continue;
        const auto a=walk(i,-1,t),b=walk(i,1,t);
        const float w=std::sin(turn(t)*0.5f);
        const int steps=std::max(3,std::min(14,int(t)+3));
        for(int k=0;k<=steps;++k) {
            const float u=float(k)/steps,p=(1-u)*(1-u),q=2*u*(1-u)*w,s=u*u,d=p+q+s;
            arcs[i].push_back({(a.x*p+in[i].x*q+b.x*s)/d,(a.y*p+in[i].y*q+b.y*s)/d});
        }
        gone[i]=2;
        for(int step:{-1,1})for(float d=0,k=float(i);;) {
            const int from=int(k),to=(from+step+n)%n;
            d+=length(step>0 ? from : to);
            if(d>=t)break;
            if(!gone[to])gone[to]=1;
            k=float(to);
        }
    }
    KeyCurve out;
    for(int i=0;i<n;++i) {
        if(gone[i]==2)out.insert(out.end(),arcs[i].begin(),arcs[i].end());
        else if(!gone[i])out.push_back({in[i].x,in[i].y});
    }
    return out;
}

// Maps knots measured on a photo to strip units, with the photo's tilt taken out.
struct KeyTrace {
    float a, b, c, d, e, f;                    // x=a*X+b*Y+c, y=d*X+e*Y+f

    KeyKnot at(float x, float y, float r=-1) const {return {a*x+b*y+c,d*x+e*y+f,r};}
    // The curve through the knots as short steps, its corners still marked. The slope at a smooth knot comes from
    // both neighbours, weighted by how near they are; between two corners the curve is straight.
    KeyCurve curve(const KeyCurve& knots, bool closed) const {
        KeyCurve k;
        for(const auto& p:knots)k.push_back(at(p.x,p.y,p.r));
        const int n=int(k.size()),sides=closed ? n : n-1;
        auto smooth=[&](int i) {return k[i].r<0 && (closed || (i>0 && i<n-1));};
        auto slope=[&](int i) {
            const auto& p=k[(i+n-1)%n];const auto& q=k[i];const auto& s=k[(i+1)%n];
            const float h0=std::hypot(q.x-p.x,q.y-p.y),h1=std::hypot(s.x-q.x,s.y-q.y);
            return KeyKnot{((q.x-p.x)*h1/h0+(s.x-q.x)*h0/h1)/(h0+h1),((q.y-p.y)*h1/h0+(s.y-q.y)*h0/h1)/(h0+h1)};
        };
        KeyCurve out;
        for(int i=0;i<sides;++i) {
            const int j=(i+1)%n;
            const auto p=k[i],q=k[j];
            const float h=std::hypot(q.x-p.x,q.y-p.y);
            out.push_back(p);
            if(!smooth(i) && !smooth(j))continue;
            KeyKnot m0{},m1{};
            if(smooth(i))m0=slope(i);
            if(smooth(j))m1=slope(j);
            if(!smooth(i))m0={1.5f*(q.x-p.x)/h-m1.x/2,1.5f*(q.y-p.y)/h-m1.y/2};
            if(!smooth(j))m1={1.5f*(q.x-p.x)/h-m0.x/2,1.5f*(q.y-p.y)/h-m0.y/2};
            const int steps=std::max(2,std::min(24,int(h/3.5f)+1));
            for(int s=1;s<steps;++s) {
                const float t=float(s)/steps,t2=t*t,t3=t2*t;
                const float a0=2*t3-3*t2+1,a1=(t3-2*t2+t)*h,b0=3*t2-2*t3,b1=(t3-t2)*h;
                out.push_back({p.x*a0+m0.x*a1+q.x*b0+m1.x*b1,p.y*a0+m0.y*a1+q.y*b0+m1.y*b1});
            }
        }
        if(!closed)out.push_back(k[n-1]);
        return out;
    }
    KeyCurve field(const KeyCurve& knots) const {return curve(knots,true);}
    KeyCurve line(const KeyCurve& knots) const {return curve(knots,false);}
    KeyOutline outline(const KeyCurve& knots, float x, float y) const {
        const auto p=at(x,y);
        return KeyOutline(keyCornersRounded(field(knots),true),p.x,p.y);
    }
    KeyOutline circle(float x, float y, float r) const {
        const auto p=at(x,y);
        KeyCurve c;
        for(int i=0;i<72;++i)c.push_back({p.x+r*std::cos(i*0.0872665f),p.y+r*std::sin(i*0.0872665f)});
        return KeyOutline(c,p.x,p.y);
    }
    // An oval w by h either side of its middle: power 2 is an ellipse, more squares it off.
    KeyOutline oval(float x, float y, float w, float h, float power) const {
        KeyCurve c;
        for(int i=0;i<96;++i) {
            const float u=std::cos(i*0.06544985f),v=std::sin(i*0.06544985f);
            const float r=std::pow(std::pow(std::fabs(u),power)+std::pow(std::fabs(v),power),-1/power);
            c.push_back(at(x+w*u*r,y+h*v*r));
        }
        const auto p=at(x,y);
        return KeyOutline(c,p.x,p.y);
    }
    // The same oval as a line to cut keys with. It starts and ends at angle from, in degrees clockwise from the
    // right, which has to be outside the key.
    KeyCurve loop(float x, float y, float w, float h, float power, float from=-90) const {
        KeyCurve c;
        for(int i=0;i<=96;++i) {
            const float a=(from+i*3.75f)*0.017453293f,u=std::cos(a),v=std::sin(a);
            const float r=std::pow(std::pow(std::fabs(u),power)+std::pow(std::fabs(v),power),-1/power);
            c.push_back(at(x+w*u*r,y+h*v*r));
        }
        return c;
    }
    // The key round photo point x, y: the field cut along every line that crosses it. Each cut leaves half the gap
    // and corners rounded to r.
    KeyOutline key(const KeyCurve& field, std::initializer_list<const KeyCurve*> lines, float x, float y, float gap,
                   float r) const;
};

// Photo knots of a shape that's the same left and right of x, from the knots of one half in order. Knots on x are
// shared.
inline KeyCurve keyBothSides(KeyCurve half, float x) {
    for(size_t i=half.size();i--;)if(std::fabs(half[i].x-x)>0.01f)half.push_back({2*x-half[i].x,half[i].y,half[i].r});
    return half;
}
inline KeyCurve keyMirrored(KeyCurve curve, float axis) {
    for(auto& p:curve)p.x=2*axis-p.x;
    return curve;
}
inline KeyOutline keyMirrored(const KeyOutline& key, float axis) {
    return KeyOutline(keyMirrored(key.line,axis),2*axis-key.cx,key.cy);
}

// Cuts a closed curve along a line, keeping the side p is on. False when the line doesn't cross it.
inline bool keyCut(KeyCurve& shape, const KeyCurve& line, KeyKnot p, float gap, float r) {
    // The line moved half the gap towards p, and run on a little so it reaches the edge it was traced to.
    const int m=int(line.size());
    float near=1e18f,side=1;
    for(int i=0;i+1<m;++i) {
        const auto& a=line[i];const auto& b=line[i+1];
        const float qx=b.x-a.x,qy=b.y-a.y,n=qx*qx+qy*qy;
        const float t=std::min(1.f,std::max(0.f,((p.x-a.x)*qx+(p.y-a.y)*qy)/n));
        const float d=std::hypot(p.x-a.x-qx*t,p.y-a.y-qy*t);
        if(d<near) {near=d;side=qx*(p.y-a.y)-qy*(p.x-a.x)>0 ? 1.f : -1.f;}
    }
    KeyCurve cut;
    for(int i=0;i<m;++i) {
        const auto& a=line[std::max(0,i-1)];const auto& b=line[std::min(m-1,i+1)];
        const float l=std::hypot(b.x-a.x,b.y-a.y),ux=(b.x-a.x)/l,uy=(b.y-a.y)/l;
        const float on=i==0 ? -4.f : i==m-1 ? 4.f : 0.f;
        cut.push_back({line[i].x-uy*side*gap*0.5f+ux*on,line[i].y+ux*side*gap*0.5f+uy*on});
    }
    struct Crossing {float along;int step;float edge;KeyKnot at;};
    std::vector<Crossing> hits;
    const int n=int(shape.size());
    for(int i=0;i+1<m;++i)for(int j=0;j<n;++j) {
        const auto& a=cut[i];const auto& b=cut[i+1];const auto& c=shape[j];const auto& d=shape[(j+1)%n];
        const float rx=b.x-a.x,ry=b.y-a.y,sx=d.x-c.x,sy=d.y-c.y,k=rx*sy-ry*sx;
        if(k==0)continue;
        const float t=((c.x-a.x)*sy-(c.y-a.y)*sx)/k,u=((c.x-a.x)*ry-(c.y-a.y)*rx)/k;
        if(t>=0 && t<1 && u>=0 && u<1)hits.push_back({i+t,i,j+u,{a.x+rx*t,a.y+ry*t,r}});
    }
    std::sort(hits.begin(),hits.end(),[](const Crossing& a,const Crossing& b) {return a.along<b.along;});
    // Every stretch of the line inside the shape takes a piece off, as a loop or a line past a notch has several.
    const KeyOutline whole(shape,p.x,p.y);
    bool done=false;
    // Where a crossing is on the shape as cut so far, as a side's number and how far along it, or -1 once it's gone.
    auto place=[&](const Crossing& c) {
        if(!done)return c.edge;
        for(size_t j=0;j<shape.size();++j) {
            const auto& a=shape[j];const auto& b=shape[(j+1)%shape.size()];
            const float qx=b.x-a.x,qy=b.y-a.y,l=qx*qx+qy*qy;
            const float t=l>0 ? std::min(0.9999f,std::max(0.f,((c.at.x-a.x)*qx+(c.at.y-a.y)*qy)/l)) : 0;
            if(std::hypot(c.at.x-a.x-qx*t,c.at.y-a.y-qy*t)<0.02f)return j+t;
        }
        return -1.f;
    };
    for(size_t h=0;h+1<hits.size();++h) {
        const float half=(hits[h].along+hits[h+1].along)*0.5f;
        const auto& a=cut[int(half)];const auto& b=cut[int(half)+1];
        if(whole.distance(a.x+(b.x-a.x)*(half-int(half)),a.y+(b.y-a.y)*(half-int(half)))>=0)continue;
        const float ends[2]={place(hits[h]),place(hits[h+1])};
        if(ends[0]<0 || ends[1]<0)continue;
        const int sides=int(shape.size());
        for(int way=0;way<2;++way) {
            const auto& from=hits[way ? h+1 : h];const auto& to=hits[way ? h : h+1];
            const float leave=ends[way],meet=ends[1-way];
            // Round the shape from one crossing to the other, then back along the line.
            KeyCurve piece{from.at};
            for(int j=(int(leave)+1)%sides;;j=(j+1)%sides) {
                if(int(leave)==int(meet) && meet>leave)break;
                piece.push_back(shape[j]);
                if(j==int(meet))break;
            }
            piece.push_back(to.at);
            if(way)for(int i=to.step+1;i<=from.step;++i)piece.push_back({cut[i].x,cut[i].y});
            else for(int i=to.step;i>from.step;--i)piece.push_back({cut[i].x,cut[i].y});
            if(KeyOutline(piece,p.x,p.y).distance(p.x,p.y)<0) {
                shape=piece;
                done=true;
                break;
            }
        }
    }
    return done;
}

inline KeyOutline KeyTrace::key(const KeyCurve& field, std::initializer_list<const KeyCurve*> lines, float x, float y,
                                float gap, float r) const {
    const auto p=at(x,y);
    KeyCurve shape=field;
    // A line that stops at another line only crosses once that one is cut, so go round until nothing changes.
    std::vector<const KeyCurve*> left(lines);
    for(bool cut=true;cut;) {
        cut=false;
        for(auto& l:left)if(l && keyCut(shape,*l,p,gap,r)) {l=nullptr;cut=true;}
    }
    return KeyOutline(keyCornersRounded(shape,true),p.x,p.y);
}

// A device's traced keys, numbered like its profile's buttons, with its round controller and the outlines of the
// surface they sit on.
struct TracedKeys {
    std::vector<KeyOutline> keys;              // no line for a controller part
    std::vector<KeyOutline> body;
    // The controller's buttons for up, down, left, right and select, -1 for none. The middle inside inner is
    // select, or dead without one; the four directions share the rest along the diagonals.
    std::array<int,5> pad{-1,-1,-1,-1,-1};
    float padX=0, padY=0, padR=0, padInner=0;
    // A five-way that isn't round and its select key: an oval one for a profile with a navigator, or the shape of the
    // controller above. The controller's radii are then its reach either way.
    KeyOutline nav, select;

    // How far a point is outside a button's touch area, 0 or less on it.
    float distance(int button, float x, float y) const {
        if(!keys[button].line.empty()) {
            const auto& k=keys[button];
            if(x<k.x0-8 || x>k.x1+8 || y<k.y0-8 || y>k.y1+8)return 1e9f;
            return k.distance(x,y);
        }
        const float dx=x-padX,dy=y-padY,r=std::hypot(dx,dy);
        const int part=(select.line.empty() ? r<=padInner : select.distance(x,y)<=0) ? 4 : std::fabs(dx)>std::fabs(dy) ? (dx<0 ? 2 : 3) : dy<0 ? 0 : 1;
        return pad[part]!=button ? 1e9f : nav.line.empty() ? r-padR : nav.distance(x,y);
    }
};
// Keys turned a quarter anticlockwise, for a phone held on its side: what was height tall runs up from there, with
// its top at left.
inline TracedKeys keyTurned(TracedKeys t, float left, float height) {
    auto turn=[&](KeyOutline& o) {
        if(o.line.empty())return;
        for(auto& p:o.line)p={left+p.y,height-p.x};
        o=KeyOutline(o.line,left+o.cy,height-o.cx);
    };
    for(auto& k:t.keys)turn(k);
    for(auto& b:t.body)turn(b);
    turn(t.nav);turn(t.select);
    t.pad={t.pad[3],t.pad[2],t.pad[0],t.pad[1],t.pad[4]};
    const float x=t.padX;
    t.padX=left+t.padY;t.padY=height-x;
    return t;
}
// A tap this far outside every key, in strip units, still goes to the nearest: the join between two keys is never dead.
constexpr float tracedKeyReach=3;
