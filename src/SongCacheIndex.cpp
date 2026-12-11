#include "global.h"

#include "SongCacheIndex.h"
#include "RageLog.h"
#include "RageFileManager.h"
#include "RageUtil.h"
#include "song.h"

/*
 * A quick explanation of song cache hashes: Each song has two hashes; a hash of the
 * song path, and a hash of the song directory.  The former is Song::GetCacheFilePath;
 * it stays the same if the contents of the directory change.  The latter is 
 * GetHashForDirectory(m_sSongDir), and changes on each modification.
 *
 * The file hash is used as the cache filename.  We don't want to use the directory
 * hash: if we do that, then we'll write a new cache file every time the song changes,
 * and they'll accumulate or we'll have to be careful to delete them.
 *
 * The directory hash is stored in here, indexed by the song path, and used to determine
 * if a song has changed.
 *
 * Another advantage of this system is that we can load songs from cache given only their
 * path; we don't have to actually look in the directory (to find out the directory hash)
 * in order to find the cache file.
 */
#define CACHE_DIR "Cache/"
#define CACHE_INDEX CACHE_DIR "index.cache"


SongCacheIndex *SONGINDEX;

CString SongCacheIndex::GetCacheFilePath( const CString &sGroup, const CString &sPath )
{
	/* Use GetHashForString, not ForFile, since we don't want to spend time
	 * checking the file size and date. */
	return ssprintf( "%s/%s/%u", CACHE_DIR, sGroup.c_str(), GetHashForString(sPath) );
}

SongCacheIndex::SongCacheIndex()
{
#ifdef __EMSCRIPTEN__
	m_bIndexDirty = false;
#endif
	ReadCacheIndex();
}

SongCacheIndex::~SongCacheIndex()
{

}

static void EmptyDir( CString dir )
{
	ASSERT(dir[dir.size()-1] == '/');

	CStringArray asCacheFileNames;
	GetDirListing( dir, asCacheFileNames );
	for( unsigned i=0; i<asCacheFileNames.size(); i++ )
	{
		if( !IsADirectory(dir + asCacheFileNames[i]) )
			FILEMAN->Remove( dir + asCacheFileNames[i] );
	}
}

void SongCacheIndex::ReadCacheIndex()
{
#ifdef __EMSCRIPTEN__
	// A failed read must not be mistaken for an already persisted index.
	m_bIndexDirty = !CacheIndex.ReadFile( CACHE_INDEX );
#else
	CacheIndex.ReadFile( CACHE_INDEX );	// don't care if this fails
#endif

	int iCacheVersion = -1;
	CacheIndex.GetValue( "Cache", "CacheVersion", iCacheVersion );
	if( iCacheVersion == FILE_CACHE_VERSION )
		return; /* OK */

	LOG->Trace( "Cache format is out of date.  Deleting all cache files." );
	EmptyDir( CACHE_DIR );
	EmptyDir( CACHE_DIR "Banners/" );
	EmptyDir( CACHE_DIR "Songs/" );
	EmptyDir( CACHE_DIR "Courses/" );

	CacheIndex.Clear();
#ifdef __EMSCRIPTEN__
	m_bIndexDirty = true;
#endif
}

void SongCacheIndex::AddCacheIndex(const CString &path, unsigned hash)
{
	if( hash == 0 )
		++hash; /* no 0 hash values */
#ifdef __EMSCRIPTEN__
	// Songs and courses share this index. Courses can recalculate their
	// derived radar data even when the original file hash is unchanged.
	// Do not shadow the immutable published index with identical bytes.
	// Missing/changed entries still persist, and failed writes are retried.
	const CString key = MangleName(path);
	unsigned previous = 0;
	int version = -1;
	const bool unchanged =
		CacheIndex.GetValue( "Cache", "CacheVersion", version ) &&
		version == FILE_CACHE_VERSION &&
		CacheIndex.GetValue( "Cache", key, previous ) && previous == hash;
	if( !unchanged )
	{
		CacheIndex.SetValue( "Cache", "CacheVersion", FILE_CACHE_VERSION );
		CacheIndex.SetValue( "Cache", key, hash );
		m_bIndexDirty = true;
	}
	if( m_bIndexDirty )
	{
		LOG->Trace( "Browser cache index write: %s (%u -> %u)", key.c_str(), previous, hash );
		m_bIndexDirty = !CacheIndex.WriteFile( CACHE_INDEX );
	}
#else
	CacheIndex.SetValue( "Cache", "CacheVersion", FILE_CACHE_VERSION );
	CacheIndex.SetValue( "Cache", MangleName(path), hash );
	CacheIndex.WriteFile( CACHE_INDEX );
#endif
}

unsigned SongCacheIndex::GetCacheHash( const CString &path ) const
{
	unsigned iDirHash;
	if( !CacheIndex.GetValue( "Cache", MangleName(path), iDirHash ) )
		return 0;
	if( iDirHash == 0 )
		++iDirHash; /* no 0 hash values */
	return iDirHash;
}

CString SongCacheIndex::MangleName( const CString &Name )
{
	/* We store paths in an INI.  We can't store '='. */
	CString ret = Name;
#ifdef __EMSCRIPTEN__
	// Root-mounted directory listings can return "//Songs/.../".
	// IniFile::ReadFile treats a leading "//" as a comment, so an
	// otherwise valid cache index entry disappeared on every reload.
	// Normalize only the serialized key, not the native song path or
	// its cache filename/directory hash.
	FixSlashesInPlace( ret );
	CollapsePath( ret, true );
	while( ret.size() > 1 && ret[0] == '/' && ret[1] == '/' )
		ret.erase( 0, 1 );
#endif
	ret.Replace( "=", "");
	return ret;
}

/*
 * (c) 2002-2003 Glenn Maynard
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
