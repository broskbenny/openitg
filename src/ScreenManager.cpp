/*
 * SM_GainFocus/SM_LoseFocus: These are sent to screens when they become the
 * topmost screen, or stop being the topmost screen.
 *
 * A few subtleties:
 *
 * With delayed screens (eg. ScreenGameplay being pre-loaded by ScreenStage), SM_GainFocus
 * isn't sent until the loaded screen actually is activated (put on the stack).
 *
 * With normal screen loads, the new screen is loaded before the old screen is destroyed.
 * This means that the old dtor is called *after* the new ctor.  If some global properties
 * (eg. GAMESTATE) are being unset by the old screen's destructor, and set by the new
 * screen's constructor, they'll happen in the wrong order.  Use SM_GainFocus and
 * SM_LoseFocus, instead.
 *
 * SM_LoseFocus is always sent after SM_GainFocus, and vice-versa: you can't gain focus
 * if you already have it, and you can't lose focus if you don't have it.
 */

#include "global.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
EM_JS(int, BrowserScreenDependenciesReady, (const char *name), {
    return globalThis.openitgPages?.prepareScreen?.(UTF8ToString(name))===false?0:1;
});
EM_JS(void, BrowserThemeActivated, (const char *name,const char *title,double elapsedMs), {
    const theme=UTF8ToString(name);
    Module.activeTheme=theme;
    if(globalThis.openitgPages)openitgPages.requestedTheme=theme;
    // Synchronize the URL without navigating or replacing the Wasm/GL/audio runtime.
    const url=new URL(location.href);
    url.searchParams.set("theme",theme);
    history.replaceState(history.state,"",url.href);
    document.title=UTF8ToString(title);
    globalThis.openitgOptionState=null;
    globalThis.openitgMenuState=null;
    if(globalThis.openitgPerformance){
        const previous=openitgPerformance.themeSwitch||{count:0};
        openitgPerformance.themeSwitch={count:previous.count+1,theme,elapsedMs};
    }
});
EM_JS(void, BrowserCancelScreenWarmup, (const char *name), {
    globalThis.openitgPages?.cancelScreenPreparation?.(UTF8ToString(name));
});
// Diagnostic timestamps mark actual native draw submissions (not the
// screen-name flag, which can change before the screen's first Draw).
EM_JS(void, BrowserStyleTransitionEvent, (const char *target,const char *event), {
    const metrics=globalThis.openitgPerformance;
    if(!metrics || !new URLSearchParams(location.search).has("diagnostics"))return;
    const to=UTF8ToString(target),kind=UTF8ToString(event),now=performance.now();
    const rows=metrics.styleTransitions||(metrics.styleTransitions=[]);
    let row=rows.at(-1);
    if(kind==="warm-start" && (!row||row.to!==to||row.firstDrawAt!==undefined||row.cancelled)){
        row={to,warmStartAt:now,gateFrames:{},earlySongReads:0};
        rows.push(row);
        if(rows.length>16)rows.shift();
    }
    if(!row||row.to!==to||row.cancelled||row.firstDrawAt!==undefined)return;
    if(kind==="warm-ready")row.warmReadyAt=now;
    else if(kind==="cancel")row.cancelled=true;
    else if(kind==="exit-hold"){
        if(row.exitHoldStartedAt===undefined)row.exitHoldStartedAt=now;
    }else if(kind==="exit-ready"){
        if(row.exitHoldStartedAt!==undefined)row.exitHoldMs=now-row.exitHoldStartedAt;
    }else if(kind==="requested"){
        row.requestedAt=now;
        const accepted=globalThis.openitgMenuAccepted;
        if(accepted?.screen==="ScreenSelectStyle2")row.acceptedAt=accepted.stamp;
    }else if(kind==="blank")row.blankStartedAt=now;
    else if(kind==="first-draw"){
        if(row.requestedAt===undefined)return;
        row.firstDrawAt=now;
        row.blankMs=row.blankStartedAt===undefined?0:now-row.blankStartedAt;
        if(row.acceptedAt!==undefined)row.acceptedToDrawMs=now-row.acceptedAt;
    }else if(row.requestedAt!==undefined && kind.startsWith("gate-")){
        const gate=kind.slice(5);
        row.gateFrames[gate]=(row.gateFrames[gate]||0)+1;
    }
});
EM_JS(void, BrowserScreenTraceBegin, (const char *name,const char *phase), {
    globalThis.openitgPages?.traceScreenBegin?.(UTF8ToString(name),UTF8ToString(phase));
});
EM_JS(void, BrowserScreenTraceEnd, (), {
    globalThis.openitgPages?.traceScreenEnd?.();
});
// Software rasterizers spend CPU cores on every redraw, even in an idle
// menu. Check once per graphics context, not once per frame.
EM_JS(int, BrowserSoftwareRenderer, (), {
    if(typeof GLctx==="undefined" || !GLctx)return 0;
    if(GLctx.__openitgSoftwareRenderer===undefined){
        const info=GLctx.getExtension('WEBGL_debug_renderer_info');
        const name=info?GLctx.getParameter(info.UNMASKED_RENDERER_WEBGL):GLctx.getParameter(GLctx.RENDERER);
        GLctx.__openitgSoftwareRenderer=/swiftshader|llvmpipe|softpipe|software rasterizer|microsoft basic render/i.test(name||'');
    }
    return GLctx.__openitgSoftwareRenderer?1:0;
});
EM_JS(void, BrowserMenuDrawDiagnostic, (int drawn, int software, int blank), {
    const performance=globalThis.openitgPerformance;
    if(!performance)return;
    const counters=performance.menuRendering||(performance.menuRendering={drawn:0,skipped:0,blankFrames:0,software:false});
    if(blank)counters.blankFrames++;
    else {
        if(drawn)counters.drawn++;
        else counters.skipped++;
        counters.software=!!software;
    }
});
struct BrowserScreenTrace {
    BrowserScreenTrace(const CString &name,const char *phase) { BrowserScreenTraceBegin(name.c_str(),phase); }
    ~BrowserScreenTrace() { BrowserScreenTraceEnd(); }
};
#endif
#include "PrefsManager.h"
#include "RageLog.h"
#include "GameSoundManager.h"
#include "RageDisplay.h"
#include "SongManager.h"
#include "RageTextureManager.h"
#include "Screen.h"
#ifdef __EMSCRIPTEN__
#include "ScreenGameplay.h"
#include "ScreenSelectMaster.h"
#include "StepMania.h"
#include "ScreenDimensions.h"
#endif
#include "ActorUtil.h"

ScreenManager*	SCREENMAN = NULL;	// global and accessable from anywhere in our program


// Screen registration
static map<CString,CreateScreenFn>	*g_pmapRegistrees = NULL;

void ScreenManager::Register( const CString& sClassName, CreateScreenFn pfn )
{
	if( g_pmapRegistrees == NULL )
		g_pmapRegistrees = new map<CString,CreateScreenFn>;

	map<CString,CreateScreenFn>::iterator iter = g_pmapRegistrees->find( sClassName );
	ASSERT_M( iter == g_pmapRegistrees->end(), ssprintf("Screen class '%s' already registered.", sClassName.c_str()) );

	(*g_pmapRegistrees)[sClassName] = pfn;
}


ScreenManager::ScreenManager()
{
	m_pSharedBGA = new Actor;

	m_bZeroNextUpdate = false;

	/* By the time this is constructed, THEME has already been set up and set to
	 * the current theme.  Call ThemeChanged(), to handle the starting theme
	 * and set up m_SystemLayer. */
	ASSERT( THEME );
	ASSERT( !THEME->GetCurThemeName().empty() );
	this->ThemeChanged();
}


ScreenManager::~ScreenManager()
{
	LOG->Trace( "ScreenManager::~ScreenManager()" );

	EmptyDeleteQueue();

	SAFE_DELETE( m_pSharedBGA );
	for( unsigned i=0; i<m_ScreenStack.size(); i++ )
		SAFE_DELETE( m_ScreenStack[i] );
	DeletePreparedScreens();
	for( unsigned i=0; i<m_OverlayScreens.size(); i++ )
		SAFE_DELETE( m_OverlayScreens[i] );
}

/* This is called when we start up, and when the theme changes or is reloaded. */
void ScreenManager::ThemeChanged()
{
	LOG->Trace( "ScreenManager::ThemeChanged" );
#ifdef __EMSCRIPTEN__
    BrowserCancelStyleWarmup();
#endif

	// reload common sounds
	m_soundStart.LoadFeedback( THEME->GetPathS("Common","start") );
	m_soundCoin.Load( THEME->GetPathS("Common","coin"), true );
	m_soundInvalid.LoadFeedback( THEME->GetPathS("Common","invalid") );
	m_soundScreenshot.LoadFeedback( THEME->GetPathS("Common","screenshot") );

	// reload overlay screens
	for( unsigned i=0; i<m_OverlayScreens.size(); i++ )
		SAFE_DELETE( m_OverlayScreens[i] );
	m_OverlayScreens.clear();

	CString sOverlays = THEME->GetMetric( "Common","OverlayScreens" );
	vector<CString> asOverlays;
	split( sOverlays, ",", asOverlays );
	for( unsigned i=0; i<asOverlays.size(); i++ )
	{
		Screen *pScreen = MakeNewScreenInternal( asOverlays[i] );
		m_OverlayScreens.push_back( pScreen );
	}
	
	this->RefreshCreditsMessages();
}

void ScreenManager::EmptyDeleteQueue()
{
	if(!m_vScreensToDelete.size())
		return;
#ifdef __EMSCRIPTEN__
    BrowserScreenTrace trace(m_vScreensToDelete.front()->GetName(),"retire");
#endif

	m_bZeroNextUpdate = true;

	for( unsigned i=0; i<m_vScreensToDelete.size(); i++ )
		SAFE_DELETE( m_vScreensToDelete[i] );

	m_vScreensToDelete.clear();

	/* Now that we've actually deleted a screen, it makes sense to clear out
	 * cached textures. */
	TEXTUREMAN->DeleteCachedTextures();
#ifndef __EMSCRIPTEN__
	TEXTUREMAN->DiagnosticOutput();
#endif
}

Screen *ScreenManager::GetTopScreen()
{
	if( m_ScreenStack.empty() )
		return NULL;
	return m_ScreenStack[m_ScreenStack.size()-1];
}

bool ScreenManager::IsStackedScreen( const Screen *pScreen ) const
{
	/* True if the screen is in the screen stack, but not the first. */
	for( unsigned i = 1; i < m_ScreenStack.size(); ++i )
		if( m_ScreenStack[i] == pScreen )
			return true;
	return false;
}

void ScreenManager::Update( float fDeltaTime )
{
	// Only update the topmost screen on the stack.

	/* Screens take some time to load.  If we don't do this, then screens
	 * receive an initial update that includes all of the time they spent
	 * loading, which will chop off their tweens.  
	 *
	 * We don't want to simply cap update times; for example, the stage
	 * screen sets a 4 second timer, preps the gameplay screen, and then
	 * displays the prepped screen after the timer runs out; this lets the
	 * load time be masked (as long as the load takes less than 4 seconds).
	 * If we cap that large update delta from the screen load, the update
	 * to load the new screen will come after 4 seconds plus the load time.
	 *
	 * So, let's just zero the first update for every screen.
	 */
	ASSERT( !m_ScreenStack.empty() || m_sDelayedScreen != "" );	// Why play the game if there is nothing showing?

	Screen* pScreen = m_ScreenStack.empty() ? NULL : GetTopScreen();
#ifdef __EMSCRIPTEN__
    BrowserScreenTrace trace(pScreen?pScreen->GetName():CString(""),"update");
    // Once an outgoing transition has chosen its next screen, keep the
    // old screen alive only for texture ownership. It must not continue
    // running its animations/messages during the asynchronous load.
    if(!m_sDelayedScreen.empty())pScreen=NULL;
#endif

	bool bFirstUpdate = pScreen && pScreen->IsFirstUpdate();
#ifdef __EMSCRIPTEN__
	// These screens queue incidental sounds to the worker. Gameplay's
	// authoritative music is started directly by StartPlayingSong, not
	// the menu worker. Never join queued decoders on their first frame.
	const bool bAsyncMenuAudio = pScreen &&
		(pScreen->GetName()=="ScreenTitleMenu" || pScreen->GetName()=="ScreenSelectStyle2" ||
		 pScreen->GetName()=="ScreenSelectMusic" || pScreen->GetName()=="ScreenSelectMusicCourse" ||
         pScreen->GetName()=="ScreenOptionsMenu" || pScreen->GetName()=="ScreenOpenITGOptions" ||
         pScreen->GetName()=="ScreenStage" || pScreen->GetName()=="ScreenGameplay" ||
         pScreen->GetName().Left(16)=="ScreenEvaluation");
#endif

	/* Loading a new screen can take seconds and cause a big jump on the new 
	 * Screen's first update.  Clamp the first update delta so that the 
	 * animations don't jump. */
	if( pScreen && m_bZeroNextUpdate )
	{
		LOG->Trace( "Zeroing this update.  Was %f", fDeltaTime );
		fDeltaTime = 0;
		m_bZeroNextUpdate = false;
	}

	if( pScreen )
		pScreen->Update( fDeltaTime );

	m_pSharedBGA->Update( fDeltaTime );

	for( unsigned i=0; i<m_OverlayScreens.size(); i++ )
		m_OverlayScreens[i]->Update( fDeltaTime );	
	
	/* The music may be started on the first update.  If we're reading from a CD,
	 * it might not start immediately.  Make sure we start playing the sound before
	 * continuing, since it's strange to start rendering before the music starts. */
	if( bFirstUpdate
#ifdef __EMSCRIPTEN__
		&& !bAsyncMenuAudio
#endif
		)
		SOUND->Flush();

#ifdef __EMSCRIPTEN__
    if(pScreen && bFirstUpdate)
        TEXTUREMAN->BrowserFinishScreenTextures(pScreen->GetName());
    // Prepare the next static menu incrementally while the style actors
    // are still visible. Leave all catalog and selected-song work lazy.
    if(m_sDelayedScreen.empty() && pScreen && pScreen==GetTopScreen() &&
        pScreen->GetName()=="ScreenSelectStyle2")
        BrowserWarmStyleDestination(pScreen);
#endif
	EmptyDeleteQueue();

	if(m_sDelayedScreen.size() != 0)
	{
#ifdef __EMSCRIPTEN__
        if(SONGMAN->BrowserBlocksScreen(m_sDelayedScreen)){
            BrowserStyleTransitionEvent(m_sDelayedScreen.c_str(),"gate-catalog");
            return;
        }
        // Only gate measured, ordinary menu transitions here. Branch
        // constructors may recursively change screens; do not defer them.
        if((m_sDelayedScreen=="ScreenSelectStyle2"||m_sDelayedScreen=="ScreenSelectMusic"||
            m_sDelayedScreen=="ScreenSelectMusicCourse"||m_sDelayedScreen=="ScreenStage"||
            m_sDelayedScreen.Left(16)=="ScreenEvaluation")&&
            !BrowserScreenReady(m_sDelayedScreen))return;
        // Hold one temporary reference to existing static menu textures.
        // The old screen still dies before the new constructor; reusable
        // images survive that short gap, while movies and song banners do not.
        struct TransitionTextureHold {
            vector<RageTexture*> held;
            TransitionTextureHold(bool menu) {
                if(menu) TEXTUREMAN->BrowserHoldMenuTextures(held);
            }
            ~TransitionTextureHold() {
                for(size_t i=0;i<held.size();++i) TEXTUREMAN->UnloadTexture(held[i]);
            }
        } transitionTextures(m_sDelayedScreen=="ScreenTitleMenu" ||
            m_sDelayedScreen=="ScreenSelectStyle2" || m_sDelayedScreen=="ScreenSelectMusic" ||
            m_sDelayedScreen=="ScreenSelectMusicCourse");
#endif
		/* We have a screen to display.  Delete the current screens and load it. */
		ClearScreenStack();
		EmptyDeleteQueue();

		/* This is the purpose of delayed screen loads: clear out the texture cache
		 * now, while there's (mostly) nothing loaded. */
		TEXTUREMAN->DeleteCachedTextures();
#ifndef __EMSCRIPTEN__
		TEXTUREMAN->DiagnosticOutput();
#endif

		LoadDelayedScreen();
	}
}


void ScreenManager::Draw()
{
#ifdef __EMSCRIPTEN__
    // Transition::EarlyAbortDraw stops drawing the finished fade before
    // the browser's chunk/texture gate is ready. Never expose the old
    // menu again: present black once, then leave that frame on-screen.
    if(!m_sDelayedScreen.empty() && !m_ScreenStack.empty()) {
        if(!m_browserTransitionBlank && DISPLAY->BeginFrame()) {
            DISPLAY->EndFrame();
            m_browserTransitionBlank=true;
            BrowserMenuDrawDiagnostic(0,0,1);
            BrowserStyleTransitionEvent(m_sDelayedScreen.c_str(),"blank");
        }
        return;
    }
    m_browserTransitionBlank=false;
#endif
	/* If it hasn't been updated yet, skip the render.  We can't call Update(0), since
	 * that'll confuse the "zero out the next update after loading a screen logic.
	 * If we don't render, don't call BeginFrame or EndFrame.  That way, we won't
	 * clear the buffer, and we won't wait for vsync. */
	if( m_ScreenStack.size() && m_ScreenStack.back()->IsFirstUpdate() )
		return;

#ifdef __EMSCRIPTEN__
    // Maintain full-rate game logic, input processing, audio and active
    // transitions. Only a settled title menu on software rendering may
    // redraw at ~30 Hz after a second without input. Hardware and all
    // gameplay drawing retain the native rate.
    Screen *menuTop=GetTopScreen();
    if(m_ScreenStack.size()==1 && menuTop && menuTop->GetName()=="ScreenTitleMenu") {
        const double now=emscripten_get_now();
        const bool software=BrowserSoftwareRenderer()!=0;
        ScreenSelectMaster *menu=dynamic_cast<ScreenSelectMaster*>(menuTop);
        if(software && menu && menu->BrowserIdleMenu() && now-m_browserTitleActivityMs>=1000 &&
            now-m_browserLastTitleRenderMs<32.0) {
            BrowserMenuDrawDiagnostic(0,1,0);
            return;
        }
        m_browserLastTitleRenderMs=now;
        BrowserMenuDrawDiagnostic(1,software,0);
    }
#endif
	if( !DISPLAY->BeginFrame() )
		return;
#ifdef __EMSCRIPTEN__
    Screen *top=GetTopScreen();
    BrowserScreenTrace trace(top?top->GetName():CString(""),"draw");
#endif

	m_pSharedBGA->Draw();

	if( !m_ScreenStack.empty() && !m_ScreenStack.back()->IsTransparent() )	// top screen isn't transparent
	{
		m_ScreenStack.back()->Draw();
	}
	else
	{
		for( unsigned i=0; i<m_ScreenStack.size(); i++ )	// Draw all screens bottom to top
			m_ScreenStack[i]->Draw();
	}

	for( unsigned i=0; i<m_OverlayScreens.size(); i++ )
		m_OverlayScreens[i]->Draw();


	DISPLAY->EndFrame();
#ifdef __EMSCRIPTEN__
    if(top && !m_browserStylePresentingDestination.empty() &&
        top->GetName()==m_browserStylePresentingDestination){
        BrowserStyleTransitionEvent(m_browserStylePresentingDestination.c_str(),"first-draw");
        m_browserStylePresentingDestination="";
    }
#endif
}


void ScreenManager::Input( const DeviceInput& DeviceI, const InputEventType type, const GameInput &GameI, const MenuInput &MenuI, const StyleInput &StyleI )
{
//	LOG->Trace( "ScreenManager::Input( %d-%d, %d-%d, %d-%d, %d-%d )", 
//		DeviceI.device, DeviceI.button, GameI.controller, GameI.button, MenuI.player, MenuI.button, StyleI.player, StyleI.col );

	#ifdef __EMSCRIPTEN__
    m_browserTitleActivityMs=emscripten_get_now();
#endif
    // First, give overlay screens a shot at the input.  If OverlayInput returns
	// true, it handled the input, so don't pass it further.  OverlayInput could
	// probably be merged with Input, but that would require changing all Input
	// overloads, as well as all MenuLeft, etc. overloads.
	for( unsigned i = 0; i < m_OverlayScreens.size(); ++i )
	{
		Screen *pScreen = m_OverlayScreens[i];
		if( pScreen->OverlayInput(DeviceI, type, GameI, MenuI, StyleI) )
			return;
	}

	// Pass input to the topmost screen.  If we have a new top screen pending, don't
	// send to the old screen, but do send to overlay screens.
	if( m_sDelayedScreen != "" )
		return;

	if( !m_ScreenStack.empty() )
		m_ScreenStack.back()->Input( DeviceI, type, GameI, MenuI, StyleI );
}

/* Just create a new screen; don't do any associated cleanup. */
Screen* ScreenManager::MakeNewScreenInternal( const CString &sScreenName )
{
#ifdef __EMSCRIPTEN__
    BrowserScreenTrace trace(sScreenName,"construct");
#endif
	LOG->Trace( "ScreenManager::MakeNewScreenInternal( %s )", sScreenName.c_str() );
	RageTimer t;
	LOG->Trace( "Loading screen name '%s'", sScreenName.c_str() );

	CString sClassName = THEME->GetMetric(sScreenName,"Class");
	
	map<CString,CreateScreenFn>::iterator iter = g_pmapRegistrees->find( sClassName );
	ASSERT_M( iter != g_pmapRegistrees->end(), ssprintf("Screen '%s' has an invalid class '%s'",sScreenName.c_str(),sClassName.c_str()) )

	CreateScreenFn pfn = iter->second;
	Screen* ret = pfn( sScreenName );

	LOG->Trace( "Loaded '%s' ('%s') in %f", sScreenName.c_str(), sClassName.c_str(), t.GetDeltaTime());

	this->ZeroNextUpdate();

	return ret;
}

Screen* ScreenManager::MakeNewScreen( const CString &sScreenName )
{
	LOG->Trace( "ScreenManager::MakeNewScreen( %s )", sScreenName.c_str() );
	m_bZeroNextUpdate = true;

	/* By default, RageSounds handles the song timer.  When we change screens, reset this;
	 * screens turn this off in SM_GainFocus if they handle timers themselves (edit). 
	 * XXX: screens should turn this on in SM_LoseFocus if they handle timers themselves, too */
	SOUND->HandleSongTimer( true );

	/* Cleanup song data.  This can free up a fair bit of memory, so do it before
	 * creating the new screen, to lower peak memory usage slightly. */
	SONGMAN->Cleanup();

	Screen* ret = MakeNewScreenInternal( sScreenName );

	/* Loading probably took a little while.  Let's reset stats.  This prevents us
	 * from displaying an unnaturally low FPS value, and the next FPS value we
	 * display will be accurate, which makes skips in the initial tween-ins more
	 * apparent. */
	DISPLAY->ResetStats();

	return ret;
}

#ifdef __EMSCRIPTEN__
bool ScreenManager::BrowserScreenReady(const CString &name)
{
    BrowserScreenTrace trace(name,"prepare");
    if(!BrowserScreenDependenciesReady(name.c_str())){
        if(name==m_sDelayedScreen)BrowserStyleTransitionEvent(name.c_str(),"gate-chunks");
        return false;
    }
    if(!TEXTUREMAN->BrowserPrepareScreenTextures(name)){
        if(name==m_sDelayedScreen)BrowserStyleTransitionEvent(name.c_str(),"gate-textures");
        return false;
    }
    return true;
}

bool ScreenManager::BrowserQueueTheme(const CString &name,const CString &destination)
{
    CStringArray themes;
    THEME->GetThemeNames(themes);
    for(size_t i=0;i<themes.size();++i){
        if(themes[i].CompareNoCase(name))continue;
        m_browserPendingTheme=themes[i];
        m_browserPendingThemeScreen=destination.empty()?"ScreenOptionsMenu":destination;
        return true;
    }
    return false;
}

bool ScreenManager::BrowserApplyPendingTheme()
{
    if(m_browserPendingTheme.empty())return false;
    const CString name=m_browserPendingTheme;
    const CString destination=m_browserPendingThemeScreen;
    m_browserPendingTheme="";
    m_browserPendingThemeScreen="";
    if(!name.CompareNoCase(THEME->GetCurThemeName()))return false;

    RageTimer cost;
    LOG->Trace("Browser native theme switch: %s -> %s",THEME->GetCurThemeName().c_str(),name.c_str());
    // This runs between engine updates, after the old option export and
    // delayed GameCommand have returned. Destroy every old themed actor
    // (including inactive and queued-for-deletion screens) with its old
    // Lua state and metrics still valid. No live actor is re-registered
    // against the new theme's Lua interpreter.
    SOUND->StopMusic();
    BrowserCancelStyleWarmup();
    m_browserStylePresentingDestination="";
    m_browserTransitionBlank=false;
    m_sDelayedScreen="";
    ClearScreenStack();
    EmptyDeleteQueue();
    DeletePreparedScreens();
    for(size_t i=0;i<m_OverlayScreens.size();++i) SAFE_DELETE(m_OverlayScreens[i]);
    m_OverlayScreens.clear();
    SAFE_DELETE(m_pSharedBGA);
    m_sLastLoadedBackgroundPath="";
    m_sSystemMessage="";
    m_sOverlayMessage="";
    TEXTUREMAN->BrowserDiscardOtherScreenTextures("");
    DISPLAY->ClearAllTextures();
    TEXTUREMAN->DoDelayedDelete();

    // Load the new metrics and scripts before constructing new overlays.
    // The logical theme dimensions can change, but a theme is not a new
    // physical video mode. In particular SDL_SetVideoMode would recreate
    // the browser GL device and invalidate every live texture.
    const CString language=THEME->GetCurLanguage();
    THEME->SwitchThemeAndLanguage(name,language,false);
    SONGMAN->LoadGroupColors();
    DISPLAY->LoadMenuPerspective(0,SCREEN_CENTER_X,SCREEN_CENTER_Y);
    DISPLAY->ChangeCentering(PREFSMAN->m_iCenterImageTranslateX,
        PREFSMAN->m_iCenterImageTranslateY,PREFSMAN->m_fCenterImageAddWidth,
        PREFSMAN->m_fCenterImageAddHeight);
    m_pSharedBGA=new Actor;
    ThemeChanged();
    SetNewScreen(destination);
    PREFSMAN->SaveGlobalPrefsToDisk();
    SaveGamePrefsToDisk();
    const CString title=THEME->GetMetric("Common","WindowTitle");
    const double elapsed=cost.GetDeltaTime()*1000.0;
    BrowserThemeActivated(name.c_str(),title.c_str(),elapsed);
    LOG->Trace("Browser native theme ready: %s (%d ms)",name.c_str(),int(elapsed));
    return true;
}

bool ScreenManager::BrowserStyleExitReady(const CString &destination)
{
    if(destination.empty())return true;
    const bool ready=destination==m_browserWarmDestination && m_browserWarmReady;
    BrowserStyleTransitionEvent(destination.c_str(),ready?"exit-ready":"exit-hold");
    return ready;
}

void ScreenManager::BrowserCancelStyleWarmup()
{
    if(m_browserWarmDestination.empty())return;
    BrowserCancelScreenWarmup(m_browserWarmDestination.c_str());
    BrowserStyleTransitionEvent(m_browserWarmDestination.c_str(),"cancel");
    if(TEXTUREMAN)TEXTUREMAN->BrowserDiscardOtherScreenTextures("");
    m_browserWarmDestination="";
    m_browserWarmReady=false;
}

void ScreenManager::BrowserWarmStyleDestination(Screen *screen)
{
    ScreenSelectMaster *style=dynamic_cast<ScreenSelectMaster*>(screen);
    const CString next=style?style->BrowserAnticipatedDestination():CString("");
    if(next!=m_browserWarmDestination){
        BrowserCancelStyleWarmup();
        m_browserWarmDestination=next;
        if(!next.empty())BrowserStyleTransitionEvent(next.c_str(),"warm-start");
    }
    if(next.empty()||m_browserWarmReady)return;
    // BrowserScreenReady limits missing-data copies to one chunk and
    // newly decoded GPU images to one per update, with existing caps.
    BrowserScreenTrace trace(next,"style-warmup");
    if(BrowserScreenReady(next)){
        m_browserWarmReady=true;
        BrowserStyleTransitionEvent(next.c_str(),"warm-ready");
    }
}

// Keep the ordinary native PrepareScreen path for every other class.
// For the concrete gameplay class, retain the inactive screen in the
// existing prepared-screen owner until all initialization phases finish.
bool ScreenManager::BrowserPrepareScreen(const CString &name,float &elapsed)
{
    RageTimer length;
    if(THEME->GetMetric(name,"Class")!="ScreenGameplay") {
        PrepareScreen(name);
        elapsed=length.GetDeltaTime();
        return true;
    }
    if(m_browserPreparingScreen.empty()) {
        m_browserPreparingScreen=name;
        m_browserDeferringGameplayInit=true;
        PrepareScreen(name);
        m_browserDeferringGameplayInit=false;
        m_browserPrepareSeconds=length.GetDeltaTime();
        return false;
    }
    ASSERT(m_browserPreparingScreen==name);
    bool complete=false;
    bool found=false;
    {
        BrowserScreenTrace trace(name,"construct");
        FOREACH(Screen*,m_vPreparedScreens,s) {
            if((*s)->GetName()!=name)continue;
            found=true;
            complete=static_cast<ScreenGameplay*>(*s)->BrowserAdvanceInitialization();
            break;
        }
    }
    ASSERT(found);
    m_browserPrepareSeconds+=length.GetDeltaTime();
    if(!complete)return false;
    elapsed=m_browserPrepareSeconds;
    m_browserPreparingScreen="";
    m_browserPrepareSeconds=0;
    return true;
}
#endif

void ScreenManager::PrepareScreen( const CString &sScreenName )
{
	m_bZeroNextUpdate = true;

	// Delete previously prepared versions of the screen.
	for( int i = (int)m_vPreparedScreens.size()-1; i>=0; i-- )
	{
		Screen *&pScreen = m_vPreparedScreens[i];
		if( pScreen->m_sName == sScreenName )
		{
			SAFE_DELETE( pScreen );
			m_vPreparedScreens.erase( m_vPreparedScreens.begin()+i );
			break;
		}
	}

	m_vPreparedScreens.push_back( MakeNewScreen(sScreenName) );
}

void ScreenManager::DeletePreparedScreens()
{
	m_bZeroNextUpdate = true;
#ifdef __EMSCRIPTEN__
    m_browserPreparingScreen="";
    m_browserPrepareSeconds=0;
#endif

	FOREACH( Screen*, m_vPreparedScreens, s )
		SAFE_DELETE( *s );
	m_vPreparedScreens.clear();

	TEXTUREMAN->DeleteCachedTextures();
}

/* Remove all screens from the stack, sending a SM_LoseFocus message to the top. 
 * (There's no need to send them to any lower screens; they don't have focus anyway,
 * and received the message when they actually lost it. */
void ScreenManager::ClearScreenStack()
{
	if( m_ScreenStack.size() )
		m_ScreenStack.back()->HandleScreenMessage( SM_LoseFocus );

	// move current screen(s) to ScreenToDelete
	m_vScreensToDelete.insert(m_vScreensToDelete.end(), m_ScreenStack.begin(), m_ScreenStack.end());
	m_ScreenStack.clear();
}

/* Add a screen to m_ScreenStack.  If Stack is true, it's added to the stack; otherwise any
 * current screens are removed.  This is the only function that adds to m_ScreenStack. */
void ScreenManager::SetFromNewScreen( Screen *pNewScreen, bool Stack )
{
	LOG->Trace( "ScreenManager::SetFromNewScreen()" );

	if( !Stack )
		ClearScreenStack();

	m_ScreenStack.push_back( pNewScreen );
	
	RefreshCreditsMessages();

	PostMessageToTopScreen( SM_GainFocus, 0 );
}

void ScreenManager::SetNewScreen( const CString &sScreenName )
{
	LOG->Trace( "ScreenManager::SetNewScreen( %s )", sScreenName.c_str() );
	ASSERT( sScreenName != "" );
	m_sDelayedScreen = sScreenName;
#ifdef __EMSCRIPTEN__
    m_browserTitleActivityMs=emscripten_get_now();
    if(sScreenName!=m_browserWarmDestination){
        BrowserCancelStyleWarmup();
        m_browserStylePresentingDestination="";
    }
    else if(!m_browserWarmDestination.empty()) {
        BrowserStyleTransitionEvent(sScreenName.c_str(),"requested");
        m_browserStylePresentingDestination=sScreenName;
        // Ownership passes to the real pending screen, which revalidates
        // readiness. Do not cancel its requests or release its textures.
        m_browserWarmDestination="";
        m_browserWarmReady=false;
    }
    if(TEXTUREMAN)TEXTUREMAN->BrowserDiscardOtherScreenTextures(sScreenName);
#endif

	/* If we're not delaying screen loads, load it now.  Otherwise, we'll load
	 * it on the next iteration.  Only delay if we already have a screen
	 * loaded; otherwise, there's no reason to delay. */
	if(!PREFSMAN->m_bDelayedScreenLoad) // || m_ScreenStack.empty() )
    {
#ifdef __EMSCRIPTEN__
        if(!m_ScreenStack.empty() && SONGMAN->BrowserBlocksScreen(sScreenName)){
            BrowserStyleTransitionEvent(sScreenName.c_str(),"gate-catalog");
            return;
        }
        if(!m_ScreenStack.empty()&&
            (sScreenName=="ScreenSelectStyle2"||sScreenName=="ScreenSelectMusic"||
             sScreenName=="ScreenSelectMusicCourse"||sScreenName=="ScreenStage"||
             sScreenName.Left(16)=="ScreenEvaluation")&&
            !BrowserScreenReady(sScreenName))return;
#endif
		LoadDelayedScreen();
    }
}

void ScreenManager::LoadDelayedScreen()
{
	m_bZeroNextUpdate = true;

retry:
	CString sScreenName = m_sDelayedScreen;
	m_sDelayedScreen = "";
#ifdef __EMSCRIPTEN__
    BrowserScreenTrace trace(sScreenName,"activate");
#endif

	Screen* pOldTopScreen = m_ScreenStack.empty() ? NULL : m_ScreenStack.back();


	//
	// Search prepped screens to see if we already have this screen available.
	// If not prepped, then make it.
	//
	Screen* pNewScreen = NULL;
	FOREACH( Screen*, m_vPreparedScreens, s )
	{
		if( (*s)->m_sName == sScreenName )
		{
			pNewScreen = *s;
			m_vPreparedScreens.erase( s );
			break;
		}
	}
	if( pNewScreen == NULL )
		pNewScreen = MakeNewScreen(sScreenName);


	if( pOldTopScreen!=NULL  &&  m_ScreenStack.back()!=pOldTopScreen )
	{
		// While constructing this Screen, it's constructor called
		// SetNewScreen again!  That SetNewScreen Command should
		// override this older one.
		SAFE_DELETE( pNewScreen );
		return;
	}

	if( PREFSMAN->m_bDelayedScreenLoad && m_sDelayedScreen != "" )
	{
		/* Same deal: the ctor called SetNewScreen again.  Delete the screen
		 * we just made, but don't delay again. */
		SAFE_DELETE( pNewScreen );
		goto retry;
	}
	
	// Load shared BGAnimation
	CString sNewBGA;
	if( pNewScreen->UsesBackground() )
		sNewBGA = THEME->GetPathB(sScreenName,"background");
	if( sNewBGA.empty() )
	{
		SAFE_DELETE( m_pSharedBGA );
		m_pSharedBGA = new Actor;
		m_sLastLoadedBackgroundPath = "";
	}
	else if( m_sLastLoadedBackgroundPath != sNewBGA )
	{
		// Create the new background before deleting the previous so that we keep
		// any common textures loaded.
		Actor *pNewBGA = ActorUtil::MakeActor( sNewBGA );
		SAFE_DELETE( m_pSharedBGA );
		m_pSharedBGA = pNewBGA;
		m_pSharedBGA->PlayCommand( "On" );

		m_sLastLoadedBackgroundPath = sNewBGA;
	}

	bool bWasOnSystemMenu = pOldTopScreen  &&  pOldTopScreen->GetScreenType() == system_menu;
	bool bIsOnSystemMenu = pNewScreen->GetScreenType() == system_menu;
	
	// If we're exiting a system menu, persist settings in case we don't exit normally
	if( bWasOnSystemMenu && !bIsOnSystemMenu )
		PREFSMAN->SaveGlobalPrefsToDisk();

	LOG->Trace("... SetFromNewScreen");
	SetFromNewScreen( pNewScreen, false );
}

void ScreenManager::AddNewScreenToTop( const CString &sScreenName )
{
	m_bZeroNextUpdate = true;

	/* Send this before making the new screen, since it might set things that will be re-set
	 * in the new screen's ctor. */
	if( m_ScreenStack.size() )
		m_ScreenStack.back()->HandleScreenMessage( SM_LoseFocus );

	Screen* pNewScreen = MakeNewScreen(sScreenName);
	SetFromNewScreen( pNewScreen, true );
}

#include "ScreenPrompt.h"
#include "ScreenTextEntry.h"
#include "ScreenMiniMenu.h"

void ScreenManager::Prompt( ScreenMessage smSendOnPop, const CString &sText, PromptType type, PromptAnswer defaultAnswer, void(*OnYes)(void*), void(*OnNo)(void*), void* pCallbackData )
{
	if( m_ScreenStack.size() )
		m_ScreenStack.back()->HandleScreenMessage( SM_LoseFocus );

	// add the new state onto the back of the array
	Screen *pNewScreen = new ScreenPrompt( "ScreenPrompt", smSendOnPop, sText, type, defaultAnswer, OnYes, OnNo, pCallbackData);
	pNewScreen->Init();
	this->ZeroNextUpdate();
	SetFromNewScreen( pNewScreen, true );
}

void ScreenManager::TextEntry( 
	ScreenMessage smSendOnPop, 
	CString sQuestion, 
	CString sInitialAnswer, 
	int iMaxInputLength,
	bool(*Validate)(CString sAnswer,CString &sErrorOut), 
	void(*OnOK)(CString sAnswer), 
	void(*OnCancel)(),
	bool bPassword
	)
{	
	if( m_ScreenStack.size() )
		m_ScreenStack.back()->HandleScreenMessage( SM_LoseFocus );

	// add the new state onto the back of the array
	Screen *pNewScreen = new ScreenTextEntry( 
		"ScreenTextEntry", 
		smSendOnPop,
		sQuestion, 
		sInitialAnswer, 
		iMaxInputLength, 
		Validate, 
		OnOK, 
		OnCancel, 
		bPassword );
	pNewScreen->Init();
	this->ZeroNextUpdate();
	SetFromNewScreen( pNewScreen, true );
}

void ScreenManager::MiniMenu( Menu* pDef, ScreenMessage SM_SendOnOK, ScreenMessage SM_SendOnCancel )
{
	if( m_ScreenStack.size() )
		m_ScreenStack.back()->HandleScreenMessage( SM_LoseFocus );

	// add the new state onto the back of the array
	ScreenMiniMenu *pNewScreen = new ScreenMiniMenu( pDef->sClassName );
	pNewScreen->Init( pDef, SM_SendOnOK, SM_SendOnCancel );
	this->ZeroNextUpdate();
	SetFromNewScreen( pNewScreen, true );
}

void ScreenManager::PopTopScreen( ScreenMessage SM )
{
	ASSERT( m_ScreenStack.size() > 0 );

	Screen* pScreenToPop = m_ScreenStack.back();	// top menu
	pScreenToPop->HandleScreenMessage( SM_LoseFocus );
	m_ScreenStack.erase(m_ScreenStack.end()-1, m_ScreenStack.end());
	m_vScreensToDelete.push_back( pScreenToPop );

	/* Post to the new top.  This must be done now; otherwise, we'll have a single
	 * frame between popping and these messages, which can result in a frame where eg.
	 * input is accepted where it shouldn't be. */
	SendMessageToTopScreen( SM );
	SendMessageToTopScreen( SM_GainFocus );
}

void ScreenManager::PostMessageToTopScreen( ScreenMessage SM, float fDelay )
{
	if( m_ScreenStack.size() )
	{
		Screen* pTopScreen = m_ScreenStack.back();
		pTopScreen->PostScreenMessage( SM, fDelay );
	}
}

void ScreenManager::SendMessageToTopScreen( ScreenMessage SM )
{
	if( m_ScreenStack.size() )
	{
		Screen* pTopScreen = m_ScreenStack.back();
		pTopScreen->HandleScreenMessage( SM );
	}
}


void ScreenManager::SystemMessage( const CString &sMessage )
{
	m_sSystemMessage = sMessage;
	LOG->Trace( "%s", sMessage.c_str() );
	MESSAGEMAN->Broadcast( "SystemMessage" );
}

void ScreenManager::SystemMessageNoAnimate( const CString &sMessage )
{
//	LOG->Trace( "%s", sMessage.c_str() );	// don't log because the caller is likely calling us every frame
	m_sSystemMessage = sMessage;
	MESSAGEMAN->Broadcast( "SystemMessageNoAnimate" );
}

void ScreenManager::HideSystemMessage()
{
	MESSAGEMAN->Broadcast( "HideSystemMessage" );
}

void ScreenManager::OverlayMessage( const CString &sMessage )
{
	m_sOverlayMessage = sMessage;
	MESSAGEMAN->Broadcast( "OverlayMessage" );
}

void ScreenManager::HideOverlayMessage()
{
	MESSAGEMAN->Broadcast( "HideOverlayMessage" );
}

void ScreenManager::RefreshCreditsMessages()
{
	MESSAGEMAN->Broadcast( "RefreshCreditText" );

	/* This is called when GAMESTATE->m_bSideIsJoined changes. */
	CString joined;
	FOREACH_HumanPlayer( pn )
	{
		if( joined != "" )
			joined += ", ";
		joined += ssprintf( "P%i", pn+1 );
	}

	if( joined == "" )
		joined = "none";

	LOG->MapLog( "JOINED", "Players joined: %s", joined.c_str() );
}

/* Always play these sounds, even if we're in a silent attract loop. */
void ScreenManager::PlayStartSound()
{
	RageSoundParams p;
	p.m_Volume = PREFSMAN->m_fSoundVolume;
	m_soundStart.PlayFeedback( &p );
}

void ScreenManager::PlayCoinSound()
{
	RageSoundParams p;
	p.m_Volume = PREFSMAN->m_fSoundVolume;
	m_soundCoin.PlayFeedback( &p );
}

void ScreenManager::PlayInvalidSound()
{
	RageSoundParams p;
	p.m_Volume = PREFSMAN->m_fSoundVolume;
	m_soundInvalid.PlayFeedback( &p );
}

void ScreenManager::PlayScreenshotSound()
{
	RageSoundParams p;
	p.m_Volume = PREFSMAN->m_fSoundVolume;
	m_soundScreenshot.PlayFeedback( &p );
}

void ScreenManager::PlaySharedBackgroundOffCommand()
{
	m_pSharedBGA->PlayCommand("Off");
}

// lua start

template<class T>
class LunaScreenManager: public Luna<T>
{
public:
	LunaScreenManager() { LUA->Register( Register ); }

	static int SetNewScreen( T* p, lua_State *L )		{ p->SetNewScreen( SArg(1) ); return 0; }
	static int GetTopScreen( T* p, lua_State *L )
	{
		Actor *pScreen = p->GetTopScreen();
		if( pScreen != NULL )
			pScreen->PushSelf(L);
		else
			lua_pushnil( L );
		return 1;
	}
	static int SystemMessage( T* p, lua_State *L )
		{ p->SystemMessage( SArg(1) ); return 0; }
	static int OverlayMessage( T* p, lua_State *L )
		{ CString sMsg = SArg(1); p->OverlayMessage( sMsg ); return 0; }
	static int HideOverlayMessage( T* p, lua_State *L )
		{ p->HideOverlayMessage(); return 0; }

	static void Register(lua_State *L)
	{
		ADD_METHOD( SetNewScreen )
		ADD_METHOD( GetTopScreen )
		ADD_METHOD( SystemMessage )
		ADD_METHOD( OverlayMessage )
		ADD_METHOD( HideOverlayMessage )

		Luna<T>::Register( L );

		// Add global singleton if constructed already.  If it's not constructed yet,
		// then we'll register it later when we reinit Lua just before 
		// initializing the display.
		if( SCREENMAN )
		{
			lua_pushstring(L, "SCREENMAN");
			SCREENMAN->PushSelf( L );
			lua_settable(L, LUA_GLOBALSINDEX);
		}
	}
};

LUA_REGISTER_CLASS( ScreenManager )
// lua end

/*
 * (c) 2001-2003 Chris Danford, Glenn Maynard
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
