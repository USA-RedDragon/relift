#include "scale_factors.h"
#include "huffCodes.h"
#include "tables.h"
#include "utility.h"
#include <string.h>

static At9Status ReadClcOffset(Channel* channel, BitReaderCxt* br);
static At9Status ReadVlcDeltaOffset(Channel* channel, BitReaderCxt* br);
static At9Status ReadVlcDistanceToBaseline(Channel* channel, BitReaderCxt* br, const int* baseline, const int baselineLength);
static At9Status ReadVlcDeltaOffsetWithBaseline(Channel* channel, BitReaderCxt* br, const int* baseline, const int baselineLength);

At9Status ReadScaleFactors(Channel * channel, BitReaderCxt * br)
{
	memset(channel->ScaleFactors, 0, sizeof(channel->ScaleFactors));

	ERROR_CHECK(ReadInt(br, 2, &channel->ScaleFactorCodingMode));
	if (channel->ChannelIndex == 0)
	{
		switch (channel->ScaleFactorCodingMode)
		{
		case 0:
			ERROR_CHECK(ReadVlcDeltaOffset(channel, br));
			break;
		case 1:
			ERROR_CHECK(ReadClcOffset(channel, br));
			break;
		case 2:
			if (channel->Block->FirstInSuperframe) return ERR_UNPACK_SCALE_FACTOR_MODE_INVALID;
			ERROR_CHECK(ReadVlcDistanceToBaseline(channel, br, channel->ScaleFactorsPrev, channel->Block->QuantizationUnitsPrev));
			break;
		case 3:
			if (channel->Block->FirstInSuperframe) return ERR_UNPACK_SCALE_FACTOR_MODE_INVALID;
			ERROR_CHECK(ReadVlcDeltaOffsetWithBaseline(channel, br, channel->ScaleFactorsPrev, channel->Block->QuantizationUnitsPrev));
			break;
		}
	}
	else
	{
		switch (channel->ScaleFactorCodingMode)
		{
		case 0:
			ERROR_CHECK(ReadVlcDeltaOffset(channel, br));
			break;
		case 1:
			ERROR_CHECK(ReadVlcDistanceToBaseline(channel, br, channel->Block->Channels[0].ScaleFactors, channel->Block->ExtensionUnit));
			break;
		case 2:
			ERROR_CHECK(ReadVlcDeltaOffsetWithBaseline(channel, br, channel->Block->Channels[0].ScaleFactors, channel->Block->ExtensionUnit));
			break;
		case 3:
			if (channel->Block->FirstInSuperframe) return ERR_UNPACK_SCALE_FACTOR_MODE_INVALID;
			ERROR_CHECK(ReadVlcDistanceToBaseline(channel, br, channel->ScaleFactorsPrev, channel->Block->QuantizationUnitsPrev));
			break;
		}
	}

	for (int i = 0; i < channel->Block->ExtensionUnit; i++)
	{
		if (channel->ScaleFactors[i] < 0 || channel->ScaleFactors[i] > 31)
		{
			return ERR_UNPACK_SCALE_FACTOR_OOB;
		}
	}

	memcpy(channel->ScaleFactorsPrev, channel->ScaleFactors, sizeof(channel->ScaleFactors));

	return ERR_SUCCESS;
}

static At9Status ReadClcOffset(Channel* channel, BitReaderCxt* br)
{
	const int maxBits = 5;
	int* sf = channel->ScaleFactors;
	int bitLength;
	ERROR_CHECK(ReadInt(br, 2, &bitLength));
	bitLength += 2;
	int baseValue = 0;
	if (bitLength < maxBits) ERROR_CHECK(ReadInt(br, maxBits, &baseValue));

	for (int i = 0; i < channel->Block->ExtensionUnit; i++)
	{
		ERROR_CHECK(ReadInt(br, bitLength, &sf[i]));
		sf[i] += baseValue;
	}
	return ERR_SUCCESS;
}

static At9Status ReadVlcDeltaOffset(Channel* channel, BitReaderCxt* br)
{
	int weightIndex;
	ERROR_CHECK(ReadInt(br, 3, &weightIndex));
	const unsigned char* weights = ScaleFactorWeights[weightIndex];

	int* sf = channel->ScaleFactors;
	int baseValue;
	ERROR_CHECK(ReadInt(br, 5, &baseValue));
	int bitLength;
	ERROR_CHECK(ReadInt(br, 2, &bitLength));
	bitLength += 3;
	const HuffmanCodebook* codebook = &HuffmanScaleFactorsUnsigned[bitLength];

	ERROR_CHECK(ReadInt(br, bitLength, &sf[0]));

	for (int i = 1; i < channel->Block->ExtensionUnit; i++)
	{
		int delta;
		ERROR_CHECK(ReadHuffmanValue(codebook, br, 0, &delta));
		sf[i] = (sf[i - 1] + delta) & (codebook->ValueMax - 1);
	}

	for (int i = 0; i < channel->Block->ExtensionUnit; i++)
	{
		sf[i] += baseValue - weights[i];
	}
	return ERR_SUCCESS;
}

static At9Status ReadVlcDistanceToBaseline(Channel* channel, BitReaderCxt* br, const int* baseline, const int baselineLength)
{
	int* sf = channel->ScaleFactors;
	int bitLength;
	ERROR_CHECK(ReadInt(br, 2, &bitLength));
	bitLength += 2;
	const HuffmanCodebook* codebook = &HuffmanScaleFactorsSigned[bitLength];
	const int unitCount = Min(channel->Block->ExtensionUnit, baselineLength);

	for (int i = 0; i < unitCount; i++)
	{
		int distance;
		ERROR_CHECK(ReadHuffmanValue(codebook, br, TRUE, &distance));
		sf[i] = (baseline[i] + distance) & 31;
	}

	for (int i = unitCount; i < channel->Block->ExtensionUnit; i++)
	{
		ERROR_CHECK(ReadInt(br, 5, &sf[i]));
	}
	return ERR_SUCCESS;
}

static At9Status ReadVlcDeltaOffsetWithBaseline(Channel* channel, BitReaderCxt* br, const int* baseline, const int baselineLength)
{
	int* sf = channel->ScaleFactors;
	int baseValue;
	ERROR_CHECK(ReadOffsetBinary(br, 5, &baseValue));
	int bitLength;
	ERROR_CHECK(ReadInt(br, 2, &bitLength));
	bitLength += 1;
	const HuffmanCodebook* codebook = &HuffmanScaleFactorsUnsigned[bitLength];
	const int unitCount = Min(channel->Block->ExtensionUnit, baselineLength);

	ERROR_CHECK(ReadInt(br, bitLength, &sf[0]));

	for (int i = 1; i < unitCount; i++)
	{
		int delta;
		ERROR_CHECK(ReadHuffmanValue(codebook, br, FALSE, &delta));
		sf[i] = (sf[i - 1] + delta) & (codebook->ValueMax - 1);
	}

	for (int i = 0; i < unitCount; i++)
	{
		sf[i] += baseValue + baseline[i];
	}

	for (int i = unitCount; i < channel->Block->ExtensionUnit; i++)
	{
		ERROR_CHECK(ReadInt(br, 5, &sf[i]));
	}
	return ERR_SUCCESS;
}
