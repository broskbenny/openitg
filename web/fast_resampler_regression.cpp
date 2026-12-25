#include "global.h"
#include "RageSoundReader_Resample_Fast.h"
#include <iostream>

class Input : public SoundReader {
    unsigned frames, ch, pos;
    int rate;
public:
    Input(unsigned frames, unsigned ch, int rate) : frames(frames), ch(ch), pos(0), rate(rate) {}
    int GetLength() const { return (int)(frames*1000/rate); }
    int SetPosition_Accurate(int ms) { pos = std::min(frames, unsigned(ms*rate/1000)); return ms; }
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
static std::vector<int16_t> read_all(SoundReader &r, unsigned ch) {
    std::vector<int16_t> result;
    std::vector<int16_t> buf(17*ch);
    for (unsigned calls=0; calls<100000; ++calls) {
        int got=r.Read(reinterpret_cast<char *>(buf.data()),buf.size()*2);
        if (got<0 || got%(2*ch) || got>int(buf.size()*2)) throw std::runtime_error("invalid byte count");
        if (!got) return result;
        result.insert(result.end(),buf.begin(),buf.begin()+got/2);
    }
    throw std::runtime_error("did not reach EOF");
}
static void test_length() {
    RageSoundReader_Resample_Fast first, reference;
    first.Open(new Input(5000,2,44100)); first.SetSampleRate(44100);
    reference.Open(new Input(5000,2,44100)); reference.SetSampleRate(44100);
    int16_t prefix[10];
    if (first.Read(reinterpret_cast<char*>(prefix),sizeof(prefix))!=sizeof(prefix)) throw std::runtime_error("short prefix");
    first.GetLength(); first.GetLength_Fast();
    auto actual=read_all(first,2), expected=read_all(reference,2);
    actual.insert(actual.begin(),prefix,prefix+10);
    if(actual!=expected) throw std::runtime_error("duration query discarded buffered frames (got "+std::to_string(actual.size()/2)+", expected "+std::to_string(expected.size()/2)+")");
}
static void test_seek() {
    RageSoundReader_Resample_Fast r;
    r.Open(new Input(100,1,22050)); r.SetSampleRate(44100);
    auto before=read_all(r,1);
    r.SetPosition_Accurate(0);
    if(read_all(r,1)!=before) throw std::runtime_error("mono seek changed sample sequence");
    r.SetPosition_Fast(0);
    if(read_all(r,1)!=before) throw std::runtime_error("fast mono seek changed sample sequence");
}
static void test_stereo() {
    RageSoundResampler r;
    r.SetChannels(2); r.SetInputSampleRate(22050); r.SetOutputSampleRate(44100);
    int16_t stereo[]={8000,-8000,8000,-8000,8000,-8000,8000,-8000};
    r.write(stereo,sizeof(stereo));
    int16_t out[16];
    if(r.read(out,sizeof(out))!=sizeof(out)) throw std::runtime_error("wrong upsampled length");
    for(int i=0;i<16;i+=2)
        if(out[i]<0 || out[i+1]>0 || out[i]!=-out[i+1])
            throw std::runtime_error("stereo channels were not frame-interleaved");
}
static void test_partial() {
    RageSoundReader_Resample_Fast r,reference;
    r.Open(new Input(100,2,22050)); r.SetSampleRate(44100);
    reference.Open(new Input(100,2,22050)); reference.SetSampleRate(44100);
    int16_t buf[4]={12345,12345,12345,12345};
    for(unsigned bytes : {0,1,2,3})
        if(r.Read(reinterpret_cast<char*>(buf),bytes)!=0 || buf[0]!=12345 || buf[1]!=12345 ||
                buf[2]!=12345 || buf[3]!=12345) throw std::runtime_error("partial frame consumed output");
    if(read_all(r,2)!=read_all(reference,2)) throw std::runtime_error("partial read changed output");
}
// A nested reader deliberately overlaps the first one's source callback.
// Shared scratch storage would let the nested reader corrupt the outer PCM.
class NestedInput : public Input {
    RageSoundReader_Resample_Fast &other;
    bool called;
public:
    NestedInput(RageSoundReader_Resample_Fast &other)
        : Input(100,2,44100), other(other), called(false) {}
    int Read(char *buf, unsigned len) {
        const int got=Input::Read(buf,len);
        if (!called) {
            called=true;
            int16_t nested[8];
            if (other.Read(reinterpret_cast<char *>(nested),sizeof(nested))!=sizeof(nested))
                throw std::runtime_error("nested read failed");
        }
        return got;
    }
};
static void test_independent_scratch() {
    RageSoundReader_Resample_Fast inner, outer, reference;
    Input *source=new Input(200,2,44100);
    source->SetPosition_Accurate(1);
    inner.Open(source); inner.SetSampleRate(44100);
    outer.Open(new NestedInput(inner)); outer.SetSampleRate(44100);
    reference.Open(new Input(100,2,44100)); reference.SetSampleRate(44100);
    if(read_all(outer,2)!=read_all(reference,2))
        throw std::runtime_error("a nested reader corrupted the first reader");
}
static void test_default_rate() {
    RageSoundReader_Resample_Fast r,reference;
    r.Open(new Input(100,2,44100));
    reference.Open(new Input(100,2,44100)); reference.SetSampleRate(44100);
    if(read_all(r,2)!=read_all(reference,2))
        throw std::runtime_error("opening a reader did not configure its initial rate");
}
int main(int argc,char **argv) {
    try {
        string selected=argc>1?argv[1]:"all";
        if(selected=="length"||selected=="all") test_length();
        if(selected=="seek"||selected=="all") test_seek();
        if(selected=="stereo"||selected=="all") test_stereo();
        if(selected=="partial"||selected=="all") test_partial();
        if(selected=="scratch"||selected=="all") test_independent_scratch();
        if(selected=="open"||selected=="all") test_default_rate();
        std::cout << "Fast resampler: " << selected << " passed\n";
    } catch(const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
}
