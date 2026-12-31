// names of the two encoders; make_mft_inf.py reads them from here for the registration in f6vid.inf
#pragma once
DEFINE_GUID(CLSID_F6EncH264, 0x4d3c6f1a, 0x92b7, 0x4e0d, 0xa1, 0x5c, 0x6b, 0x8e, 0x27, 0xf0, 0x35, 0x91);
DEFINE_GUID(CLSID_F6EncHevc, 0x8a51e2c4, 0x17fd, 0x4b36, 0x9d, 0x0e, 0xc3, 0x74, 0x5b, 0xa2, 0x68, 0x1f);
#define F6ENC_NAME_H264 L"Poco F6 H.264 video encoder"
#define F6ENC_NAME_HEVC L"Poco F6 HEVC video encoder"
#define F6ENC_URL_H264 L"f6vid-encoder-h264"
#define F6ENC_URL_HEVC L"f6vid-encoder-hevc"
#define F6ENC_VENDOR L"VEN_QCOM"
