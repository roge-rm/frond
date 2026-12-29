#pragma once

#include "../uarm/uarm/camera_input.h"
#include <vector>

// digcam.dll reads a row of halfwords below ROWA. Preview format and rate are provisional.
struct Be300Camera {
    static constexpr unsigned width = 320, height = 240;
    CameraSource source{};
    uint16_t reg[23]{};
    uint8_t sensor[256]{};
    uint32_t phase{};
    uint64_t frame{};
    std::vector<uint8_t> pixels, rgb;
    bool inserted{}, irq{}, fenced{};

    void disarm() {
        if (source.disarm) source.disarm(source.context);
        source = {};
    }
    void fence(bool on) {
        fenced = on;
        if (source.fence) source.fence(source.context,on);
    }
    bool running() const { return (reg[5] & 16) && !irq; }
    bool advance(unsigned ticks, unsigned hz) {
        if (irq) {
            // CardGetStatus sees the pulse in the interrupt and waits for it to end before reading.
            phase+=ticks;
            if (phase < hz/1000) return false;
            phase*=15;
            irq=false;
            return true;
        }
        if (!running()) return false;
        uint64_t elapsed = phase + uint64_t(ticks)*15;
        phase = elapsed % hz;
        if (elapsed < hz) return false;
        unsigned w=(reg[1]&0xc000)==0xc000 ? 160 : width;
        unsigned h=w*3/4;
        rgb.resize(w*h*3);
        pixels.resize(width*height*2);
        if (w != 160 || fenced || !source.pull || !source.pull(source.context,w,h,frame,rgb.data()))
            cameraTestPattern(w,h,frame,rgb.data());
        for (unsigned i=0; i<w*h; i+=2) {
            unsigned dst=2*((i/w)*width+i%w);
            int y0,u0,v0,y1,u1,v1;
            cameraRgbToYcc(&rgb[3*i],y0,u0,v0);
            cameraRgbToYcc(&rgb[3*i+3],y1,u1,v1);
            pixels[dst]=y0;
            pixels[dst+1]=(u0+u1)/2;
            pixels[dst+2]=y1;
            pixels[dst+3]=(v0+v1)/2;
        }
        ++frame;
        phase = 0;
        irq = true;
        return true;
    }

    uint64_t access(unsigned a, bool write, uint16_t value, unsigned n) {
        if (a < 0xe000) {
            // Synthetic manufacturer tuple gives the B27B CIS checksum in CE camera registry key.
            static constexpr uint8_t cis[] = {
                1,3,0xdb,1,0xff, 0x18,2,0xdf,1,
                0x15,25,4,1,'C','A','M','E','R','A',' ','C','A','R','D',' ',
                'M','N','6','7','3','2','7','4',0,0,0xff,
                0x21,2,8,0, 0x1a,5,1,1,0,2,1,
                0x1b,8,0xc1,0x41,0x19,1,0xb5,0x1e,0x64,0x20,
                0x20,4,0x0b,0,0x09,0x51,0xff};
            unsigned i = (a-0xd000)/2;
            return (a&1) || i>=sizeof cis ? 0xff : cis[i];
        }
        if (a < 0xe400) {
            unsigned index = unsigned(reg[0])*width*2 + (a-0xe000);
            // The preview loop reads halfwords and the still loop reads pairs.
            if (write || n>8 || a+n>0xe000+width*2 || index+n>pixels.size()) return 0;
            uint64_t data=0;
            while (n) data=(data<<8)|pixels[index+--n];
            return data;
        }
        unsigned i = (a-0xe400)/2;
        if (i>=23) return 0xffff;
        if (write) {
            reg[i]=value;
            if (i==5 && (value&8)) {
                irq=false;
                reg[i]&=~8u;
            }
            // Serial controller transfer completes synchronously.
            if (i==11 && (value&64)) {
                uint8_t address = reg[8];
                if (value&32) reg[10]=sensor[address];
                else sensor[address]=reg[9];
                reg[i]&=~64u;
            }
        }
        return reg[i];
    }

    template<class A>
    void state(A& a) {
        if constexpr(A::loading) disarm();
        a.DoBool(inserted);
        if (!inserted) return;
        for (auto& v : reg) a.Do16(v);
        a.DoBuffer(sensor,sizeof sensor).Do32(phase).Do64(frame).DoBool(irq);
        if (frame) {
            pixels.resize(width*height*2);
            a.DoBuffer(pixels.data(),pixels.size());
        }
    }
};
