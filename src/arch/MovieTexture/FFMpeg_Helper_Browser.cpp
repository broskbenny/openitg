/* FFmpeg 7 decoder for the original movie-texture scheduler. Custom AVIO
 * uses RageFile, so archive members and HTTP range-backed files work alike. */
#include "global.h"
#include "FFMpeg_Helper.h"
#include "RageSurface.h"
#include "RageLog.h"
#include <cerrno>
#include <climits>

AVPixelFormat_t AVPixelFormats[5] = {
    {32, {0xff000000, 0x00ff0000, 0x0000ff00, 0x000000ff}, avcodec::AV_PIX_FMT_RGBA, true, true},
    {0, {0,0,0,0}, avcodec::AV_PIX_FMT_NB, true, false}
};

static CString VideoError(int error)
{
    char message[256];
    avcodec::av_strerror(error, message, sizeof(message));
    return message;
}

static int ReadVideo(void *opaque, uint8_t *buffer, int count)
{
    RageFile *file = static_cast<RageFile *>(opaque);
    const int n = file->Read(buffer, count);
    return n > 0 ? n : (n == 0 ? AVERROR_EOF : AVERROR(EIO));
}

static int64_t SeekVideo(void *opaque, int64_t offset, int whence)
{
    RageFile *file = static_cast<RageFile *>(opaque);
    if (whence & AVSEEK_SIZE) return file->GetFileSize();
    whence &= ~AVSEEK_FORCE;
    if (offset > INT_MAX || offset < INT_MIN) return AVERROR(EINVAL);
    int64_t target = offset;
    if (whence == SEEK_CUR) target += file->Tell();
    else if (whence == SEEK_END) target += file->GetFileSize();
    else if (whence != SEEK_SET) return AVERROR(EINVAL);
    if (target < 0 || target > INT_MAX) return AVERROR(EINVAL);
    const int pos = file->Seek(int(target));
    return pos < 0 ? AVERROR(EIO) : pos;
}

FFMpeg_Helper::FFMpeg_Helper(): pkt(NULL), frame(NULL), m_pFile(NULL),
    m_ioctx(NULL), m_fctx(NULL), m_cctx(NULL), m_stream(NULL), m_swsctx(NULL)
{
    Init();
}

FFMpeg_Helper::~FFMpeg_Helper() { Close(); }

void FFMpeg_Helper::Init()
{
    eof = 0;
    m_havePacket = m_sentEOF = false;
    m_firstPTS = AV_NOPTS_VALUE;
    m_width = m_height = -1;
    LastFrameDelay = 1.0f / 30;
    CurrentTimestamp = 0;
    FrameNumber = -1;
}

void FFMpeg_Helper::RegisterProtocols() {}

CString FFMpeg_Helper::Open(CString path)
{
    Close();
    Init();
    m_pFile = new RageFile;
    if (!m_pFile->Open(path, RageFile::READ)) return m_pFile->GetError();
    uint8_t *buffer = static_cast<uint8_t *>(avcodec::av_malloc(32768));
    if (!buffer) return "Cannot allocate video input buffer";
    m_ioctx = avcodec::avio_alloc_context(buffer, 32768, 0, m_pFile, ReadVideo, NULL, SeekVideo);
    if (!m_ioctx) { avcodec::av_free(buffer); return "Cannot allocate video input context"; }
    m_fctx = avcodec::avformat_alloc_context();
    if (!m_fctx) return "Cannot allocate format context";
    m_fctx->pb = m_ioctx;
    m_fctx->flags |= AVFMT_FLAG_CUSTOM_IO;
    int err = avcodec::avformat_open_input(&m_fctx, NULL, NULL, NULL);
    if (err < 0) return VideoError(err);
    err = avcodec::avformat_find_stream_info(m_fctx, NULL);
    if (err < 0) return VideoError(err);
    const avcodec::AVCodec *codec = NULL;
    err = avcodec::av_find_best_stream(m_fctx, avcodec::AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (err < 0) return VideoError(err);
    m_stream = m_fctx->streams[err];
    m_cctx = avcodec::avcodec_alloc_context3(codec);
    if (!m_cctx) return "Cannot allocate video decoder";
    err = avcodec::avcodec_parameters_to_context(m_cctx, m_stream->codecpar);
    if (err < 0) return VideoError(err);
    m_cctx->thread_count = 1; // Engine already provides a decoder worker.
    err = avcodec::avcodec_open2(m_cctx, codec, NULL);
    if (err < 0) return VideoError(err);
    m_width = m_cctx->width;
    m_height = m_cctx->height;
    if (m_width <= 0 || m_height <= 0) return "Invalid video dimensions";
    avcodec::AVRational rate = avcodec::av_guess_frame_rate(m_fctx, m_stream, NULL);
    if (rate.num > 0 && rate.den > 0) LastFrameDelay = float(rate.den) / rate.num;
    pkt = avcodec::av_packet_alloc();
    frame = avcodec::av_frame_alloc();
    if (!pkt || !frame) return "Cannot allocate decoded video frame";
    LOG->Info("Browser video decoder: %s (%dx%d)", codec->name, m_width, m_height);
    return "";
}

void FFMpeg_Helper::Close()
{
    if (m_swsctx) { avcodec::sws_freeContext(m_swsctx); m_swsctx = NULL; }
    avcodec::av_frame_free(&frame);
    avcodec::av_packet_free(&pkt);
    avcodec::avcodec_free_context(&m_cctx);
    if (m_fctx) avcodec::avformat_close_input(&m_fctx);
    if (m_ioctx) {
        avcodec::av_freep(&m_ioctx->buffer);
        avcodec::avio_context_free(&m_ioctx);
    }
    SAFE_DELETE(m_pFile);
    m_stream = NULL;
}

int FFMpeg_Helper::GetFrame()
{
    if (!m_cctx || !frame || !pkt) return -1;
    for (;;) {
        int result = avcodec::avcodec_receive_frame(m_cctx, frame);
        if (result == 0) {
            ++FrameNumber;
            int64_t stamp = frame->best_effort_timestamp;
            if (stamp != AV_NOPTS_VALUE) {
                if (m_firstPTS == AV_NOPTS_VALUE) m_firstPTS = stamp;
                const float pos = float(double(stamp - m_firstPTS) * avcodec::av_q2d(m_stream->time_base));
                CurrentTimestamp = max(CurrentTimestamp, pos);
            } else if (FrameNumber > 0) CurrentTimestamp += LastFrameDelay;
            if (frame->duration > 0)
                LastFrameDelay = float(double(frame->duration) * avcodec::av_q2d(m_stream->time_base));
            return 1;
        }
        if (result == AVERROR_EOF) return 0;
        if (result != AVERROR(EAGAIN)) { LOG->Warn("Video decode: %s", VideoError(result).c_str()); return -1; }
        if (m_sentEOF) return 0;
        if (!m_havePacket && !eof) {
            for (;;) {
                result = avcodec::av_read_frame(m_fctx, pkt);
                if (result < 0) {
                    if (result != AVERROR_EOF) { LOG->Warn("Video read: %s", VideoError(result).c_str()); return -1; }
                    eof = 1;
                    break;
                }
                if (pkt->stream_index == m_stream->index) { m_havePacket = true; break; }
                avcodec::av_packet_unref(pkt);
            }
        }
        result = avcodec::avcodec_send_packet(m_cctx, m_havePacket ? pkt : NULL);
        if (result == AVERROR(EAGAIN)) {
            // receive_frame already reported EAGAIN: avoid an infinite loop.
            LOG->Warn("Video decoder failed to accept input");
            return -1;
        }
        if (result < 0 && result != AVERROR_EOF) { LOG->Warn("Video packet: %s", VideoError(result).c_str()); return -1; }
        if (m_havePacket) { avcodec::av_packet_unref(pkt); m_havePacket = false; }
        else m_sentEOF = true;
    }
}

float FFMpeg_Helper::GetTimestamp() const { return CurrentTimestamp; }
int FFMpeg_Helper::GetRawFrameNumber() { return FrameNumber; }

void FFMpeg_Helper::RenderFrame(RageSurface *img, int tex_fmt, int width, int height)
{
    if (!img || !frame || width <= 0 || height <= 0 || width > img->w || height > img->h) return;
    m_swsctx = avcodec::sws_getCachedContext(m_swsctx, frame->width, frame->height,
        static_cast<avcodec::AVPixelFormat>(frame->format), width, height,
        AVPixelFormats[tex_fmt].pf, SWS_BILINEAR, NULL, NULL, NULL);
    if (!m_swsctx) { LOG->Warn("Cannot allocate video conversion context"); return; }
    uint8_t *dest[4] = {img->pixels, NULL, NULL, NULL};
    int pitch[4] = {img->pitch, 0, 0, 0};
    avcodec::sws_scale(m_swsctx, frame->data, frame->linesize, 0, frame->height, dest, pitch);
}
