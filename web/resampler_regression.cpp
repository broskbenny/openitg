#include "global.h"
#include "RageSoundReader_Resample_Good.h"
#include <iostream>
#include <cstdlib>
#include <cmath>

class Input : public SoundReader {
    unsigned frames, ch, pos;
    int rate;
public:
    Input(unsigned frames, unsigned ch, int rate) : frames(frames), ch(ch), pos(0), rate(rate) {}
    int GetLength() const { return (int)(frames*1000/rate); }
    int SetPosition_Accurate(int ms) {
        pos = std::min(frames, unsigned(ms*rate/1000));
        return ms;
    }
    int Read(char *buf, unsigned len) {
        unsigned n = std::min(frames-pos,len/(2*ch));
        int16_t *d = reinterpret_cast<int16_t *>(buf);
        for(unsigned i=0;i<n;++i) for(unsigned j=0;j<ch;++j)
            d[i*ch+j] = int16_t(int(((pos+i)*233U+j*109U)%4003U)-2001);
        pos+=n; return n*2*ch;
    }
    SoundReader *Copy() const { return new Input(*this); }
    int GetSampleRate() const { return rate; }
    unsigned GetNumChannels() const { return ch; }
    bool IsStreamingFromDisk() const { return false; }
};
static std::vector<int16_t> read_all(RageSoundReader_Resample_Good &r, unsigned ch, unsigned chunk) {
    std::vector<int16_t> result;
    std::vector<int16_t> buf(chunk*ch+8, 12345);
    for (unsigned calls=0; calls<100000; ++calls) {
        std::fill(buf.begin(),buf.end(),12345);
        const int got=r.Read(reinterpret_cast<char *>(buf.data()),chunk*ch*2);
        if(got<0||got>int(chunk*ch*2)||got%(ch*2)) throw std::runtime_error("invalid byte count");
        for(unsigned i=got/2;i<buf.size();++i)
            if(buf[i]!=12345) throw std::runtime_error("write beyond output");
        if(!got) return result;
        result.insert(result.end(),buf.begin(),buf.begin()+got/2);
    }
    throw std::runtime_error("reader did not reach EOF");
}
static std::vector<int16_t> read_case(unsigned n, unsigned ch, unsigned in, unsigned out, unsigned chunk, bool hq) {
    RageSoundReader_Resample_Good r;
    r.Open(new Input(n,ch,in)); r.SetHighQuality(hq); r.SetSampleRate(out);
    auto result=read_all(r,ch,chunk);
    const double ideal=double(n)*out/in;
    // The filter's internal chunk boundaries can round fractional ratios
    // slightly differently; integer ratios have exact frame counts.
    const double tolerance=(out%in==0)?0:2;
    if(std::abs(double(result.size()/ch)-ideal)>tolerance)
        throw std::runtime_error("incorrect frame count");
    return result;
}
int main() {
    unsigned cases=0;
    for (bool hq : {false,true})
        for(unsigned n : {0,1,7,100,4079,4096,4097,8000})
            for(unsigned ch : {1,2})
                for(unsigned in : {22050,44100,48000})
                    for(unsigned out : {22050,44100,48000}) {
                        try {
                            auto expected=read_case(n,ch,in,out,8192,hq); ++cases;
                            for(unsigned chunk : {1,17,1024,4096}) {
                                if (read_case(n,ch,in,out,chunk,hq)!=expected)
                                    throw std::runtime_error("chunk sizes changed PCM output");
                                ++cases;
                            }
                        } catch(const std::exception& e) {
                            std::cerr << "frames=" << n << " channels=" << ch
                                << " inputRate=" << in << " outputRate=" << out
                                << " highQuality=" << hq << ": " << e.what() << "\n";
                            return 1;
                        }
                    }
    RageSoundReader_Resample_Good r;
    r.Open(new Input(100,2,22050)); r.SetSampleRate(44100);
    int16_t untouched[4]={12345,12345,12345,12345};
    for(unsigned bytes : {0,1,2,3})
        if(r.Read(reinterpret_cast<char*>(untouched),bytes)!=0 || untouched[0]!=12345 ||
                untouched[1]!=12345 || untouched[2]!=12345 || untouched[3]!=12345)
            throw std::runtime_error("incomplete frame modified output");
    auto data=read_all(r,2,17);
    if(data!=read_case(100,2,22050,44100,8192,false)) throw std::runtime_error("short read changed data");
    for(unsigned bytes : {0,1,2,3,4,8})
        if(r.Read(reinterpret_cast<char*>(untouched),bytes)!=0) throw std::runtime_error("EOF not stable");
    r.SetPosition_Accurate(0);
    if(read_all(r,2,17)!=data) throw std::runtime_error("seek reset changed output");
    std::cout << cases << " frame-count and chunk-invariance cases passed; short/empty reads, EOF and seek passed.\n";
}
