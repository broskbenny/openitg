/*
 * Texture garbage collection policies:
 *
 * Default: When DelayedDelete is off, delete unused textures immediately.
 *          When on, only delete textures when we change themes, on DoDelayedDelete().
 *          This is what you get if you call LoadTexture() on a texture that isn't
 *          loaded.
 *
 * Cached:  When DelayedDelete is off, delete unused textures when we change screens.
 *          When on, treat as Default.  This is used to precache textures that aren't
 *          loaded immediately; use CacheTexture.
 *
 * Volatile: Delete unused textures once they've been used at least once.  Ignore
 *           DelayedDelete.
 *
 *           This is for banners.  We don't want to load all low-quality banners in
 *           memory at once, since it might be ten megs of textures, and we don't
 *           need to, since we can reload them very quickly.  We don't want to keep
 *           high quality textures in memory, either, although it's unlikely that a
 *           player could actually view all banners long enough to transition to them
 *           all in the course of one song select screen.
 *
 * Permanent: Never delete the texture.  This is only used for BannerCache=2 mode.
 *
 * Policy priority is in the order PERMANENT, CACHED, VOLATILE, DEFAULT.  Textures that
 * are loaded DEFAULT can be changed to VOLATILE and CACHED; VOLATILE textures can only
 * be changed to CACHED.  CACHED flags are normally set explicitly on a per-texture
 * basis.  VOLATILE flags are set for all banners, but banners which are explicitly
 * set to CACHED should stay CACHED.  Finally, all textures, when they're finally used,
 * are loaded as NORMAL, and that should never override.
 */
	
#include "global.h"
#include "RageTextureManager.h"
#include "RageBitmapTexture.h"
#include "arch/MovieTexture/MovieTexture.h"
#include "RageLog.h"
#include "RageDisplay.h"
#include "Foreach.h"
#include "ActorUtil.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
// Record the actual native ID before adjustment. Do not invent a
// texture policy or infer native hints from the filename.
EM_JS(void, BrowserTraceTexture, (const char *filename,const char *hints,
    int maxSize,int mipmaps,int alpha,int gray,int depth,int dither,int stretch,int pink,int policy), {
    const trace=globalThis.openitgPages?.traceTexture;
    if(trace)trace([UTF8ToString(filename),UTF8ToString(hints),
        maxSize,mipmaps,alpha,gray,depth,dither,stretch,pink,policy]);
});
EM_JS(int, BrowserReadTexturePlan, (const char *screen,int index,char *filename,
    int filenameSize,char *hints,int hintsSize,int *fields), {
    const row=globalThis.openitgPages?.screenTextureAt?.(UTF8ToString(screen),index);
    if(row===null)return -1;
    if(row===false)return 2;
    if(!row)return 0;
    if(lengthBytesUTF8(row[0])>=filenameSize||lengthBytesUTF8(row[1])>=hintsSize)return 2;
    stringToUTF8(row[0],filename,filenameSize);stringToUTF8(row[1],hints,hintsSize);
    for(let i=0;i<9;i++)HEAP32[(fields>>2)+i]=row[i+2];
    return 1;
});
#endif

RageTextureManager*		TEXTUREMAN		= NULL;

RageTextureManager::RageTextureManager()
{
	m_iNoWarnAboutOddDimensions = 0;
	m_TexturePolicy = RageTextureID::TEX_DEFAULT;
}

RageTextureManager::~RageTextureManager()
{
#ifdef __EMSCRIPTEN__
    BrowserReleaseScreenTextures();
	// Final engine shutdown may join outstanding workers.
	for (auto *texture : m_browserRetired) delete texture;
	m_browserRetired.clear();
#endif
	FOREACHM( RageTextureID, RageTexture*, m_mapPathToTexture, i )
	{
		RageTexture* pTexture = i->second;
		if( pTexture->m_iRefCount )
			LOG->Trace( "TEXTUREMAN LEAK: '%s', RefCount = %d.", i->first.filename.c_str(), pTexture->m_iRefCount );
		SAFE_DELETE( pTexture );
	}
}

void RageTextureManager::Update( float fDeltaTime )
{
#ifdef __EMSCRIPTEN__
	for (auto it = m_browserRetired.begin(); it != m_browserRetired.end(); )
	{
		if (!(*it)->BrowserRetireReady()) { ++it; continue; }
		delete *it;
		it = m_browserRetired.erase(it);
	}
#endif
	FOREACHM( RageTextureID, RageTexture*, m_mapPathToTexture, i )
	{
		RageTexture* pTexture = i->second;
		pTexture->Update( fDeltaTime );
	}
}

void RageTextureManager::AdjustTextureID( RageTextureID &ID ) const
{
	if( ID.iColorDepth == -1 )
		ID.iColorDepth = m_Prefs.m_iTextureColorDepth;
	ID.iMaxSize = min( ID.iMaxSize, m_Prefs.m_iMaxTextureResolution );
	if( m_Prefs.m_bMipMaps )
		ID.bMipMaps = true;
}

bool RageTextureManager::IsTextureRegistered( RageTextureID ID ) const
{
	AdjustTextureID(ID);
	return m_mapPathToTexture.find(ID) != m_mapPathToTexture.end();
}

/* If you've set up a texture yourself, register it here so it can be referenced
 * and deleted by ID.  This takes ownership; the texture will be freed according to
 * its GC policy. */
void RageTextureManager::RegisterTexture( RageTextureID ID, RageTexture *pTexture )
{
	AdjustTextureID(ID);

	/* Make sure we don't already have a texture with this ID.  If we do, the
	 * caller should have used it. */
	std::map<RageTextureID, RageTexture*>::iterator p = m_mapPathToTexture.find(ID);
	if( p != m_mapPathToTexture.end() )
	{
		/* Oops, found the texture. */
		RageException::Throw( "Custom texture \"%s\" already registered!", ID.filename.c_str() );
	}

	m_mapPathToTexture[ID] = pTexture;
}

// Load and unload textures from disk.
RageTexture* RageTextureManager::LoadTextureInternal( RageTextureID ID )
{
#ifdef __EMSCRIPTEN__
    BrowserTraceTexture(ID.filename.c_str(),ID.AdditionalTextureHints.c_str(),
        ID.iMaxSize,ID.bMipMaps,ID.iAlphaBits,ID.iGrayscaleBits,ID.iColorDepth,
        ID.bDither,ID.bStretch,ID.bHotPinkColorKey,ID.Policy);
#endif
	CHECKPOINT_M( ssprintf( "RageTextureManager::LoadTexture(%s).", ID.filename.c_str() ) );

	AdjustTextureID(ID);

	/* We could have two copies of the same bitmap if there are equivalent but
	 * different paths, e.g. "Bitmaps\me.bmp" and "..\Rage PC Edition\Bitmaps\me.bmp". */
	std::map<RageTextureID, RageTexture*>::iterator p = m_mapPathToTexture.find(ID);
	if( p != m_mapPathToTexture.end() )
	{
		/* Found the texture.  Just increase the refcount and return it. */
		RageTexture* pTexture = p->second;
		pTexture->m_iRefCount++;
		return pTexture;
	}

	// The texture is not already loaded.  Load it.
	CString sExt = GetExtension( ID.filename );
	sExt.MakeLower();

	RageTexture* pTexture;
	if( ActorUtil::GetFileType( ID.filename ) == FT_Movie )
		pTexture = RageMovieTexture::Create( ID );
	else
		pTexture = new RageBitmapTexture( ID );

	m_mapPathToTexture[ID] = pTexture;

	return pTexture;
}

/* Load a normal texture.  Use this call to actually use a texture. */
RageTexture* RageTextureManager::LoadTexture( RageTextureID ID )
{
	RageTexture* pTexture = LoadTextureInternal( ID );
	if( pTexture )
		pTexture->m_bWasUsed = true;
	return pTexture;
}

void RageTextureManager::CacheTexture( RageTextureID ID )
{
	RageTexture* pTexture = LoadTextureInternal( ID );
	pTexture->GetPolicy() = min( pTexture->GetPolicy(), RageTextureID::TEX_CACHED );
	UnloadTexture( pTexture );
}

void RageTextureManager::VolatileTexture( RageTextureID ID )
{
	RageTexture* pTexture = LoadTextureInternal( ID );
	pTexture->GetPolicy() = min( pTexture->GetPolicy(), RageTextureID::TEX_VOLATILE );
	UnloadTexture( pTexture );
}

void RageTextureManager::PermanentTexture( RageTextureID ID )
{
	RageTexture* pTexture = LoadTextureInternal( ID );
	pTexture->GetPolicy() = min( pTexture->GetPolicy(), RageTextureID::TEX_PERMANENT );
	UnloadTexture( pTexture );
}

#ifdef __EMSCRIPTEN__
bool RageTextureManager::BrowserPrepareScreenTextures(const CString &screen)
{
    if(m_browserPreparedScreen!=screen){
        BrowserReleaseScreenTextures();
        m_browserPreparedScreen=screen;
    }
    // Hold only the pending screen's traced static images. Existing
    // resident textures cost no new allocation; each new decode/upload
    // returns to the browser before the next image.
    while(m_browserPreparedIndex<128 && m_browserPreparedBytes<16u*1024u*1024u){
        char filename[1024],hints[256];
        int fields[9];
        const int state=BrowserReadTexturePlan(screen.c_str(),m_browserPreparedIndex,
            filename,sizeof(filename),hints,sizeof(hints),fields);
        if(state<0)return false;
        if(!state)return true;
        ++m_browserPreparedIndex;
        if(state!=1)continue;
        RageTextureID id(filename);
        id.AdditionalTextureHints=hints;
        id.iMaxSize=fields[0];id.bMipMaps=fields[1];id.iAlphaBits=fields[2];
        id.iGrayscaleBits=fields[3];id.iColorDepth=fields[4];id.bDither=fields[5];
        id.bStretch=fields[6];id.bHotPinkColorKey=fields[7];
        id.Policy=RageTextureID::TexPolicy(fields[8]);
        const bool existing=IsTextureRegistered(id);
        RageTexture *t=LoadTexture(id);
        if(!t)continue;
        m_browserPreparedTextures.push_back(t);
        if(!existing){
            m_browserPreparedBytes+=size_t(t->GetTextureWidth())*t->GetTextureHeight()*4;
            return false;
        }
    }
    return true;
}
void RageTextureManager::BrowserReleaseScreenTextures()
{
    for(auto *t:m_browserPreparedTextures)UnloadTexture(t);
    m_browserPreparedTextures.clear();
    m_browserPreparedScreen="";
    m_browserPreparedIndex=0;
    m_browserPreparedBytes=0;
}
void RageTextureManager::BrowserFinishScreenTextures(const CString &screen)
{
    // Shared background actors and first-update actors are constructed
    // after the screen constructor. Retain the exact prewarm references
    // until those actors have acquired their own references.
    if(m_browserPreparedScreen==screen)BrowserReleaseScreenTextures();
}
void RageTextureManager::BrowserDiscardOtherScreenTextures(const CString &screen)
{
    if(m_browserPreparedScreen!=screen)BrowserReleaseScreenTextures();
}
void RageTextureManager::BrowserHoldMenuTextures( vector<RageTexture*> &held )
{
	FOREACHM( RageTextureID, RageTexture*, m_mapPathToTexture, i )
	{
		RageTexture *t=i->second;
		if( !t->m_iRefCount || t->IsAMovie() || t->GetPolicy()!=RageTextureID::TEX_DEFAULT ||
		    t->GetID().filename.Left(8).CompareNoCase("/Themes/")!=0 ) continue;
		// Only already-referenced static theme images, and only for this
		// transition. No additional cache budget or persistent retention.
		++t->m_iRefCount;
		held.push_back(t);
	}
}
#endif

void RageTextureManager::UnloadTexture( RageTexture *t )
{
	if( t == NULL )
		return;

	t->m_iRefCount--;
	ASSERT( t->m_iRefCount >= 0 );

	if( t->m_iRefCount )
		return; /* Can't unload textures that are still referenced. */

	if( t->GetPolicy() == RageTextureID::TEX_PERMANENT )
		return; /* Never unload TEX_PERMANENT textures. */
	bool bDeleteThis = false;

	/* Always unload movies, so we don't waste time decoding. */
	if( t->IsAMovie() )
		bDeleteThis = true;

	/* Delete normal textures immediately unless m_bDelayedDelete is is on. */
	if( t->GetPolicy() == RageTextureID::TEX_DEFAULT && !m_Prefs.m_bDelayedDelete )
		bDeleteThis = true;

	/* Delete volatile textures after they've been used at least once. */
	if( t->GetPolicy() == RageTextureID::TEX_VOLATILE && t->m_bWasUsed )
		bDeleteThis = true;
	
	if( bDeleteThis )
		DeleteTexture( t );
}

void RageTextureManager::DeleteTexture( RageTexture *t )
{
	ASSERT( t->m_iRefCount == 0 );
	LOG->Trace( "RageTextureManager: deleting '%s'.", t->GetID().filename.c_str() );

	FOREACHM( RageTextureID, RageTexture*, m_mapPathToTexture, i )
	{
		if( i->second == t )
		{
			m_mapPathToTexture.erase( i );	// remove map entry
#ifdef __EMSCRIPTEN__
			// The movie worker admission limit bounds retired ownership. Never
			// fall back to a blocking join when several movies retire together.
			if (t->BrowserBeginRetire())
			{
				m_browserRetired.push_back(t);
				return;
			}
#endif
			SAFE_DELETE( t );	// free the texture
			return;
		}
	}

	ASSERT(0);	// we tried to delete a texture that wasn't loaded.
}

void RageTextureManager::GarbageCollect( GCType type )
{
	// Search for old textures with refcount==0 to unload
	LOG->Trace("Performing texture garbage collection.");

	for( std::map<RageTextureID, RageTexture*>::iterator i = m_mapPathToTexture.begin();
		i != m_mapPathToTexture.end(); )
	{
		std::map<RageTextureID, RageTexture*>::iterator j = i;
		i++;

		CString sPath = j->first.filename;
		RageTexture* t = j->second;

		if( t->m_iRefCount )
			continue; /* Can't unload textures that are still referenced. */
		if( t->GetPolicy() == RageTextureID::TEX_PERMANENT )
			continue; /* Keep permanent textures, but collect the other entries. */

		bool bDeleteThis = false;
		if( type==screen_changed )
		{
			switch( t->GetPolicy() )
			{
			case RageTextureID::TEX_DEFAULT: 
				/* If m_bDelayedDelete, wait until delayed_delete.  If !m_bDelayedDelete,
				 * it should have been deleted when it reached no references, but we
				 * might have just changed the preference. */
				if( !m_Prefs.m_bDelayedDelete )
					bDeleteThis = true;
				break;
			case RageTextureID::TEX_CACHED:
				if( !m_Prefs.m_bDelayedDelete )
					bDeleteThis = true;
				break;
			case RageTextureID::TEX_VOLATILE:
				bDeleteThis = true;
				break;
			default: ASSERT(0);
			}
		}

		/* This happens when we change themes; free all textures. */
		if( type==delayed_delete )
			bDeleteThis = true;
			
		if( bDeleteThis )
			DeleteTexture( t );
	}
}


void RageTextureManager::ReloadAll()
{
	TEXTUREMAN->DisableOddDimensionWarning();

	/* Let's get rid of all unreferenced textures, so we don't reload a
	 * ton of cached data that we're not necessarily going to use. */
	DoDelayedDelete();

	FOREACHM( RageTextureID, RageTexture*, m_mapPathToTexture, i )
	{
		i->second->Reload();
	}

	TEXTUREMAN->EnableOddDimensionWarning();
}

/* In some cases, changing the display mode will reset the rendering context,
 * releasing all textures.  We don't want to reload immediately if that happens,
 * since we might be changing texture preferences too, which also may have to reload
 * textures.  Instead, tell all textures that their texture ID is invalid, so it
 * doesn't try to free it later when we really do reload (since that ID might be
 * associated with a different texture).  Ack. */
void RageTextureManager::InvalidateTextures()
{
	FOREACHM( RageTextureID, RageTexture*, m_mapPathToTexture, i )
	{
		RageTexture* pTexture = i->second;
		pTexture->Invalidate();
	}
}

bool RageTextureManager::SetPrefs( RageTextureManagerPrefs prefs )
{
	bool bNeedReload = false;
	if( m_Prefs != prefs )
		bNeedReload = true;

	m_Prefs = prefs;
	
	ASSERT( m_Prefs.m_iTextureColorDepth==16 || m_Prefs.m_iTextureColorDepth==32 );
	ASSERT( m_Prefs.m_iMovieColorDepth==16 || m_Prefs.m_iMovieColorDepth==32 );
	return bNeedReload;
}

void RageTextureManager::DiagnosticOutput() const
{
	unsigned iCount = distance( m_mapPathToTexture.begin(), m_mapPathToTexture.end() );
	LOG->Trace( "%u textures loaded:", iCount );

	int iTotal = 0;
	FOREACHM_CONST( RageTextureID, RageTexture*, m_mapPathToTexture, i )
	{
		const RageTextureID &ID = i->first;
		const RageTexture *pTex = i->second;

		CString sDiags = DISPLAY->GetTextureDiagnostics( pTex->GetTexHandle() );
		CString sStr = ssprintf( "%3ix%3i (%2i)", pTex->GetTextureHeight(), pTex->GetTextureWidth(),
			pTex->m_iRefCount );

		if( sDiags != "" )
			sStr += " " + sDiags;

		LOG->Trace( " %-40s %s", sStr.c_str(), Basename(ID.filename).c_str() );
		iTotal += pTex->GetTextureHeight() * pTex->GetTextureWidth();
	}
	LOG->Trace( "total %3i texels", iTotal );
}

/*
 * Copyright (c) 2001-2004 Chris Danford, Glenn Maynard
 * All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, and/or sell copies of the Software, and to permit persons to
 * whom the Software is furnished to do so, provided that the above
 * copyright notice(s) and this permission notice appear in all copies of
 * the Software and that both the above copyright notice(s) and this
 * permission notice appear in supporting documentation.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF
 * THIRD PARTY RIGHTS. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS
 * INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY SPECIAL INDIRECT
 * OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS
 * OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR
 * OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
 * PERFORMANCE OF THIS SOFTWARE.
 */
