#include "decinit.h"
#include "decoder.h"
#include "libatrac9.h"
#include "structures.h"
#include <stdlib.h>
#include <string.h>

void* Atrac9GetHandle(void)
{
	return calloc(1, sizeof(Atrac9Handle));
}

void Atrac9ReleaseHandle(void* handle)
{
	free(handle);
}

int Atrac9InitDecoder(void* handle, unsigned char * pConfigData)
{
	return InitDecoder(handle, pConfigData, 16);
}

int Atrac9Decode(void* handle, const unsigned char *pAtrac9Buffer, short *pPcmBuffer, int *pNBytesUsed)
{
	return Decode(handle, pAtrac9Buffer, ((Atrac9Handle*)handle)->Config.FrameBytes, (unsigned char*)pPcmBuffer, pNBytesUsed);
}

int Atrac9GetCodecInfo(void* handle, Atrac9CodecInfo * pCodecInfo)
{
	CodecInfo info;
	int rc = GetCodecInfo(handle, &info);
	if (!rc) memcpy(pCodecInfo, &info, sizeof(info));
	return rc;
}