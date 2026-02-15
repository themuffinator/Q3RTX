/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#ifdef USE_LOCAL_HEADERS
#	include "SDL3/SDL.h"
#else
#	include <SDL3/SDL.h>
#endif

#include "../qcommon/q_shared.h"
#include "../client/snd_local.h"
#include "../client/client.h"

qboolean snd_inited = qfalse;

extern cvar_t *s_khz;
cvar_t *s_sdlBits;
cvar_t *s_sdlChannels;
cvar_t *s_sdlDevSamps;
cvar_t *s_sdlMixSamps;

/* The audio callback. All the magic happens here. */
static int dmapos = 0;
static int dmasize = 0;
static Uint8 *sdlPlaybackBuffer = NULL;
static int sdlPlaybackBufferSize = 0;

static SDL_AudioStream *sdlPlaybackStream = NULL;
static SDL_AudioDeviceID sdlPlaybackDevice = 0;
static int sdlPlaybackFrames = 0;

#ifdef USE_VOIP
#define USE_SDL_AUDIO_CAPTURE

static SDL_AudioStream *sdlCaptureStream = NULL;
static cvar_t *s_sdlCapture;
static float sdlMasterGain = 1.0f;
#endif


/*
===============
SNDDMA_AudioCallback
===============
*/
static qboolean SNDDMA_EnsurePlaybackBuffer( int len )
{
	if ( len <= sdlPlaybackBufferSize )
		return qtrue;

	sdlPlaybackBuffer = (Uint8 *) realloc( sdlPlaybackBuffer, len );
	if ( sdlPlaybackBuffer == NULL )
	{
		sdlPlaybackBufferSize = 0;
		Com_DPrintf( "Failed to grow SDL playback stream buffer to %d bytes.\n", len );
		return qfalse;
	}

	sdlPlaybackBufferSize = len;
	return qtrue;
}

static void SNDDMA_AudioCallback( void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount )
{
	int len = additional_amount;
	int pos;
	(void)userdata;
	(void)total_amount;

	if ( len <= 0 )
		return;

	if ( !SNDDMA_EnsurePlaybackBuffer( len ) )
		return;

	pos = ( dmapos * ( dma.samplebits / 8 ) );
	if ( pos >= dmasize )
		dmapos = pos = 0;

	if (!snd_inited)  /* shouldn't happen, but just in case... */
	{
		SDL_memset( sdlPlaybackBuffer, '\0', len );
	}
	else
	{
		int tobufend = dmasize - pos;  /* bytes to buffer's end. */
		int len1 = len;
		int len2 = 0;

		if (len1 > tobufend)
		{
			len1 = tobufend;
			len2 = len - len1;
		}
		memcpy( sdlPlaybackBuffer, dma.buffer + pos, len1 );
		if (len2 <= 0)
			dmapos += (len1 / (dma.samplebits/8));
		else  /* wraparound? */
		{
			memcpy( sdlPlaybackBuffer + len1, dma.buffer, len2 );
			dmapos = (len2 / (dma.samplebits/8));
		}
	}

	if (dmapos >= dmasize)
		dmapos = 0;

#ifdef USE_SDL_AUDIO_CAPTURE
	if (sdlMasterGain != 1.0f)
	{
		int i;
		if (dma.isfloat && (dma.samplebits == 32))
		{
			float *ptr = (float *) sdlPlaybackBuffer;
			len /= sizeof (*ptr);
			for (i = 0; i < len; i++, ptr++)
			{
				*ptr *= sdlMasterGain;
			}
		}
		else if (dma.samplebits == 16)
		{
			Sint16 *ptr = (Sint16 *) sdlPlaybackBuffer;
			len /= sizeof (*ptr);
			for (i = 0; i < len; i++, ptr++)
			{
				*ptr = (Sint16) (((float) *ptr) * sdlMasterGain);
			}
		}
		else if (dma.samplebits == 8)
		{
			Uint8 *ptr = (Uint8 *) sdlPlaybackBuffer;
			len /= sizeof (*ptr);
			for (i = 0; i < len; i++, ptr++)
			{
				*ptr = (Uint8) (((float) *ptr) * sdlMasterGain);
			}
		}
	}
#endif

	if ( !SDL_PutAudioStreamData( stream, sdlPlaybackBuffer, additional_amount ) )
	{
		Com_DPrintf( "SDL_PutAudioStreamData() failed: %s\n", SDL_GetError() );
	}
}

static const struct
{
	uint16_t	enumFormat;
	const char	*stringFormat;
} formatToStringTable[ ] =
{
	{ SDL_AUDIO_U8, "SDL_AUDIO_U8" },
	{ SDL_AUDIO_S8, "SDL_AUDIO_S8" },
	{ SDL_AUDIO_S16LE, "SDL_AUDIO_S16LE" },
	{ SDL_AUDIO_S16BE, "SDL_AUDIO_S16BE" },
	{ SDL_AUDIO_S32LE, "SDL_AUDIO_S32LE" },
	{ SDL_AUDIO_S32BE, "SDL_AUDIO_S32BE" },
	{ SDL_AUDIO_F32LE, "SDL_AUDIO_F32LE" },
	{ SDL_AUDIO_F32BE, "SDL_AUDIO_F32BE" }
};

static int formatToStringTableSize = ARRAY_LEN( formatToStringTable );

/*
===============
SNDDMA_PrintAudiospec
===============
*/
static void SNDDMA_PrintAudiospec(const char *str, const SDL_AudioSpec *spec)
{
	const char *fmt = NULL;
	int i;

	Com_Printf( "%s:\n", str );

	for ( i = 0; i < formatToStringTableSize; i++ ) {
		if( spec->format == formatToStringTable[ i ].enumFormat ) {
			fmt = formatToStringTable[ i ].stringFormat;
		}
	}

	if ( fmt ) {
		Com_Printf( "  Format:   %s\n", fmt );
	} else {
		Com_Printf( "  Format:   " S_COLOR_RED "UNKNOWN\n");
	}

	Com_Printf( "  Freq:     %d\n", (int) spec->freq );
	Com_Printf( "  Channels: %d\n", (int) spec->channels );
}


static int SNDDMA_KHzToHz( int khz )
{
	switch ( khz )
	{
		default:
		case 22: return 22050;
		case 48: return 48000;
		case 44: return 44100;
		case 11: return 11025;
		case  8: return  8000;
	}
}


/*
===============
SNDDMA_Init
===============
*/
qboolean SNDDMA_Init( void )
{
	SDL_AudioSpec desired;
	SDL_AudioSpec streamSpec;
	SDL_AudioSpec deviceSpec;
	int tmp;

	if ( snd_inited )
		return qtrue;

	//if ( !s_sdlBits )
	{
		s_sdlBits = Cvar_Get( "s_sdlBits", "16", CVAR_ARCHIVE_ND | CVAR_LATCH );
		Cvar_CheckRange( s_sdlBits, "8", "16", CV_INTEGER );
		Cvar_SetDescription( s_sdlBits, "Bits per-sample to request for SDL audio output (possible options: 8 or 16). When set to 0 it uses 16." );

		s_sdlChannels = Cvar_Get( "s_sdlChannels", "2", CVAR_ARCHIVE_ND | CVAR_LATCH );
		Cvar_CheckRange( s_sdlChannels, "1", "2", CV_INTEGER );
		Cvar_SetDescription( s_sdlChannels, "Number of audio channels to request for SDL audio output. The Quake 3 audio mixer only supports mono and stereo. Additional channels are silent." );

		s_sdlDevSamps = Cvar_Get( "s_sdlDevSamps", "0", CVAR_ARCHIVE_ND | CVAR_LATCH );
		Cvar_SetDescription( s_sdlDevSamps, "Number of audio samples to provide to the SDL audio output device. When set to 0 it picks a value based on s_sdlSpeed." );
		s_sdlMixSamps = Cvar_Get( "s_sdlMixSamps", "0", CVAR_ARCHIVE_ND | CVAR_LATCH );
		Cvar_SetDescription( s_sdlMixSamps, "Number of audio samples for Quake 3's audio mixer when using SDL audio output." );
	}

	Com_Printf( "SDL_Init( SDL_INIT_AUDIO )... " );

	if ( !SDL_Init( SDL_INIT_AUDIO ) )
	{
		Com_Printf( "FAILED (%s)\n", SDL_GetError() );
		return qfalse;
	}

	Com_Printf( "OK\n" );

	Com_Printf( "SDL audio driver is \"%s\".\n", SDL_GetCurrentAudioDriver() );

	SDL_zero( desired );
	SDL_zero( streamSpec );
	SDL_zero( deviceSpec );

	desired.freq = SNDDMA_KHzToHz( s_khz->integer );
	if ( desired.freq == 0 )
		desired.freq = 22050;

	tmp = s_sdlBits->integer;
	if ( tmp < 16 )
		tmp = 8;

	desired.format = ((tmp == 16) ? SDL_AUDIO_S16 : SDL_AUDIO_U8);
	desired.channels = s_sdlChannels->integer;

	sdlPlaybackStream = SDL_OpenAudioDeviceStream( SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired, SNDDMA_AudioCallback, NULL );
	if ( sdlPlaybackStream == NULL )
	{
		Com_Printf( "SDL_OpenAudioDeviceStream() failed: %s\n", SDL_GetError() );
		SDL_QuitSubSystem( SDL_INIT_AUDIO );
		return qfalse;
	}

	if ( !SDL_GetAudioStreamFormat( sdlPlaybackStream, &streamSpec, NULL ) )
	{
		Com_DPrintf( "SDL_GetAudioStreamFormat() failed: %s\n", SDL_GetError() );
		streamSpec = desired;
	}

	sdlPlaybackDevice = SDL_GetAudioStreamDevice( sdlPlaybackStream );
	if ( sdlPlaybackDevice == 0 )
	{
		Com_Printf( "SDL_GetAudioStreamDevice() failed: %s\n", SDL_GetError() );
		SDL_DestroyAudioStream( sdlPlaybackStream );
		sdlPlaybackStream = NULL;
		SDL_QuitSubSystem( SDL_INIT_AUDIO );
		return qfalse;
	}

	if ( !SDL_GetAudioDeviceFormat( sdlPlaybackDevice, &deviceSpec, &sdlPlaybackFrames ) )
	{
		Com_DPrintf( "SDL_GetAudioDeviceFormat() failed: %s\n", SDL_GetError() );
		deviceSpec = streamSpec;
		sdlPlaybackFrames = 0;
	}

	SNDDMA_PrintAudiospec( "SDL_AudioStream format", &streamSpec );
	SNDDMA_PrintAudiospec( "SDL_AudioDevice format", &deviceSpec );
	Com_Printf( "  Device frames: %d\n", sdlPlaybackFrames );

	// dma.samples needs to be big, or id's mixer will just refuse to
	//  work at all; we need to keep it significantly bigger than the
	//  amount of SDL callback samples, and just copy a little each time
	//  the callback runs.
	// 32768 is what the OSS driver filled in here on my system. I don't
	//  know if it's a good value overall, but at least we know it's
	//  reasonable...this is why I let the user override.
	tmp = s_sdlMixSamps->integer;
	if ( !tmp )
	{
		int callbackFrames = sdlPlaybackFrames;

		if ( callbackFrames <= 0 )
		{
			callbackFrames = s_sdlDevSamps->integer;
			if ( callbackFrames <= 0 )
			{
				if ( streamSpec.freq <= 11025 )
					callbackFrames = 256;
				else if ( streamSpec.freq <= 22050 )
					callbackFrames = 512;
				else if ( streamSpec.freq <= 44100 )
					callbackFrames = 1024;
				else
					callbackFrames = 2048;
			}
		}

		tmp = ( callbackFrames * streamSpec.channels ) * 10;
	}

	// samples must be divisible by number of channels
	tmp -= tmp % streamSpec.channels;
	// round up to next power of 2
	tmp = log2pad( tmp, 1 );

	dmapos = 0;
	dma.samplebits = SDL_AUDIO_BITSIZE( streamSpec.format );
	dma.isfloat = SDL_AUDIO_ISFLOAT( streamSpec.format );
	dma.channels = streamSpec.channels;
	dma.samples = tmp;
	dma.fullsamples = dma.samples / dma.channels;
	dma.submission_chunk = 1;
	dma.speed = streamSpec.freq;
	dmasize = (dma.samples * (dma.samplebits/8));
	dma.buffer = calloc(1, dmasize);
	if ( dma.buffer == NULL )
	{
		Com_Printf( "Failed to allocate %d bytes for SDL audio buffer.\n", dmasize );
		SDL_DestroyAudioStream( sdlPlaybackStream );
		sdlPlaybackStream = NULL;
		sdlPlaybackDevice = 0;
		sdlPlaybackFrames = 0;
		SDL_QuitSubSystem( SDL_INIT_AUDIO );
		return qfalse;
	}

#ifdef USE_SDL_AUDIO_CAPTURE
	// !!! FIXME: some of these capture values should be cvars.
	s_sdlCapture = Cvar_Get( "s_sdlCapture", "1", CVAR_ARCHIVE | CVAR_LATCH );
	Cvar_SetDescription( s_sdlCapture, "Set to 1 to enable SDL audio capture." );
	// !!! FIXME: pulseaudio capture records audio the entire time the program is running. https://bugzilla.libsdl.org/show_bug.cgi?id=4087
	if (Q_stricmp(SDL_GetCurrentAudioDriver(), "pulseaudio") == 0)
	{
		Com_Printf("SDL audio capture support disabled for pulseaudio (https://bugzilla.libsdl.org/show_bug.cgi?id=4087)\n");
	}
	else if (!s_sdlCapture->integer)
	{
		Com_Printf("SDL audio capture support disabled by user ('+set s_sdlCapture 1' to enable)\n");
	}
#if USE_MUMBLE
	else if (cl_useMumble->integer)
	{
		Com_Printf("SDL audio capture support disabled for Mumble support\n");
	}
#endif
	else
	{
		/* !!! FIXME: list available devices and let cvar specify one, like OpenAL does */
		SDL_AudioSpec spec;
		SDL_zero(spec);
		spec.freq = 48000;
		spec.format = SDL_AUDIO_S16;
		spec.channels = 1;
		sdlCaptureStream = SDL_OpenAudioDeviceStream( SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, NULL, NULL );
		Com_Printf( "SDL capture stream %s.\n",
				    (sdlCaptureStream == NULL) ? "failed to open" : "opened" );
	}

	sdlMasterGain = 1.0f;
#endif

	Com_Printf("Starting SDL audio callback...\n");
	if ( !SDL_ResumeAudioStreamDevice( sdlPlaybackStream ) )
	{
		Com_Printf( "SDL_ResumeAudioStreamDevice() failed: %s\n", SDL_GetError() );
#ifdef USE_SDL_AUDIO_CAPTURE
		if ( sdlCaptureStream )
		{
			SDL_DestroyAudioStream( sdlCaptureStream );
			sdlCaptureStream = NULL;
		}
#endif
		SDL_DestroyAudioStream( sdlPlaybackStream );
		sdlPlaybackStream = NULL;
		sdlPlaybackDevice = 0;
		sdlPlaybackFrames = 0;
		free( dma.buffer );
		dma.buffer = NULL;
		dmapos = dmasize = 0;
		SDL_QuitSubSystem( SDL_INIT_AUDIO );
		return qfalse;
	}
	// don't unpause the capture device; we'll do that in StartCapture.

	Com_Printf("SDL audio initialized.\n");
	snd_inited = qtrue;
	return qtrue;
}


/*
===============
SNDDMA_GetDMAPos
===============
*/
int SNDDMA_GetDMAPos( void )
{
	return dmapos;
}


/*
===============
SNDDMA_Shutdown
===============
*/
void SNDDMA_Shutdown( void )
{
	if ( sdlPlaybackStream != NULL )
	{
		Com_Printf("Closing SDL audio playback stream...\n");
		SDL_DestroyAudioStream( sdlPlaybackStream );
		Com_Printf("SDL audio playback stream closed.\n");
		sdlPlaybackStream = NULL;
		sdlPlaybackDevice = 0;
		sdlPlaybackFrames = 0;
	}

#ifdef USE_SDL_AUDIO_CAPTURE
	if ( sdlCaptureStream )
	{
		Com_Printf("Closing SDL audio capture stream...\n");
		SDL_DestroyAudioStream( sdlCaptureStream );
		Com_Printf("SDL audio capture stream closed.\n");
		sdlCaptureStream = NULL;
	}
#endif

	if ( SDL_WasInit( SDL_INIT_AUDIO ) )
		SDL_QuitSubSystem( SDL_INIT_AUDIO );

	free( sdlPlaybackBuffer );
	sdlPlaybackBuffer = NULL;
	sdlPlaybackBufferSize = 0;

	free( dma.buffer );
	dma.buffer = NULL;
	dmapos = dmasize = 0;
	snd_inited = qfalse;
	Com_Printf("SDL audio shut down.\n");
}


/*
===============
SNDDMA_Submit

Send sound to device if buffer isn't really the dma buffer
===============
*/
void SNDDMA_Submit( void )
{
	if ( sdlPlaybackStream != NULL )
		SDL_UnlockAudioStream( sdlPlaybackStream );
}


/*
===============
SNDDMA_BeginPainting
===============
*/
void SNDDMA_BeginPainting( void )
{
	if ( sdlPlaybackStream != NULL )
		SDL_LockAudioStream( sdlPlaybackStream );
}


#ifdef USE_VOIP
void SNDDMA_StartCapture(void)
{
#ifdef USE_SDL_AUDIO_CAPTURE
	if ( sdlCaptureStream )
	{
		SDL_ClearAudioStream( sdlCaptureStream );
		SDL_ResumeAudioStreamDevice( sdlCaptureStream );
	}
#endif
}


int SNDDMA_AvailableCaptureSamples(void)
{
#ifdef USE_SDL_AUDIO_CAPTURE
	// divided by 2 to convert from bytes to (mono16) samples.
	if ( sdlCaptureStream )
	{
		int available = SDL_GetAudioStreamAvailable( sdlCaptureStream );
		return available > 0 ? ( available / 2 ) : 0;
	}
	return 0;
#else
	return 0;
#endif
}


void SNDDMA_Capture(int samples, byte *data)
{
#ifdef USE_SDL_AUDIO_CAPTURE
	// multiplied by 2 to convert from (mono16) samples to bytes.
	if ( sdlCaptureStream )
	{
		int got = SDL_GetAudioStreamData( sdlCaptureStream, data, samples * 2 );
		if ( got < 0 )
			got = 0;
		if ( got < samples * 2 )
			SDL_memset( data + got, '\0', ( samples * 2 ) - got );
	}
	else
#endif
	{
		SDL_memset(data, '\0', samples * 2);
	}
}

void SNDDMA_StopCapture(void)
{
#ifdef USE_SDL_AUDIO_CAPTURE
	if ( sdlCaptureStream )
	{
		SDL_PauseAudioStreamDevice( sdlCaptureStream );
	}
#endif
}

void SNDDMA_MasterGain( float val )
{
#ifdef USE_SDL_AUDIO_CAPTURE
	sdlMasterGain = val;
#endif
}
#endif
