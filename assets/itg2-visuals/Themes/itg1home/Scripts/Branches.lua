function GetScreenSelectLanguageNextScreen()
	if ProductID() == "In The Groove" or ProductID() == "In The Groove Demo" then 
		return "ScreenCheckProductKey"
	end
	return "ScreenCompany"
end

function EvaluationNextScreen()
	local AnyUnlocksToCelebrate = UNLOCKMAN:AnyUnlocksToCelebrate()
	if( AnyUnlocksToCelebrate ) then Trace( "AnyUnlocksToCelebrate" ) else Trace( "not AnyUnlocksToCelebrate" ) end
	
	local Failed = AllFailed()
	if( Failed ) then Trace( "Failed" ) else Trace( "not Failed" ) end

	local Final = GAMESTATE:IsFinalStage()
	if( Final ) then Trace( "Final stage" ) else Trace( "Not final stage" ) end

	if AnyUnlocksToCelebrate then return "ScreenUnlockCelebrate" end
	if not GAMESTATE:IsEventMode() and (Failed or Final) then return "ScreenNameEntryTraditional" end
	return SongSelectionScreen();
end

function GetGameplayNextScreen()
	Trace( "GetGameplayNextScreen: " )
	Trace( " AllFailed = "..tostring(STATSMAN:GetCurStageStats():AllFailed()) )
	Trace( " IsEventMode = "..tostring(GAMESTATE:IsEventMode()) )

	if IsPlayingWorkout() then return ScreenAfterGameplayWorkout() end

	if IsNetConnected() then return "ScreenNetEvaluation" end

	if( GAMESTATE:GetPlayMode()==PLAY_MODE_RAVE ) then return "ScreenEvaluationRave" end
	
	-- Never show evaluation for training.
	if IsPlayingTutorial() then
		return EvaluationNextScreen()
	end

	return "ScreenEvaluationStage"
end

function SelectEndingScreen()
	if GAMESTATE:GetEnv("ForceGoodEnding") == "1" or GetBestFinalGrade() <= 04 then return "ScreenEndingGood" end
	return "ScreenEndingNormal"
end

function ScreenAfterGameplayWorkout()
	if GAMESTATE:GetPlayMode() == PLAY_MODE_NONSTOP then return "ScreenEvaluationNonstopWorkout" end
	if GAMESTATE:GetPlayMode() == PLAY_MODE_ENDLESS then return "ScreenEvaluationNonstopWorkout" end
	return "ScreenEvaluationStageWorkout"
end

function GetScreenEvaluationNonstopWorkoutNextScreen()
	if GAMESTATE:GetPlayMode() == PLAY_MODE_ENDLESS then return "ScreenWorkoutMenu" end
	return "ScreenSelectMusicCourse"
end

function GetSelectMusicNext()
	if SCREENMAN:GetTopScreen():GetGoToOptions() then
		return SelectFirstOptionsScreen()
	else
		return "ScreenStage"
	end
end

function GetGameplayScreen()
	if IsPlayingWorkout() then
		return "ScreenGameplayWorkout"
	end
	if IsPlayingTutorial() then
		return "ScreenGameplayTraining"
	end

	return "ScreenGameplay"
end

function GetNetworkScreen()
	if IsNetSMOnline() then return "ScreenCaution" end

	return "ScreenOptionsService"
end

function SongSelectionScreen()
	if GAMESTATE:IsCourseMode() then return "ScreenSelectMusicCourse" end
	if IsNetConnected() then ReportStyle() end
	if IsNetSMOnline() then return SMOnlineScreen() end
	if IsNetConnected() then return "ScreenNetSelectMusic" end
	return "ScreenSelectMusic"
end

function SMOnlineScreen()
	if not IsSMOnlineLoggedIn(PLAYER_1) and GAMESTATE:IsPlayerEnabled(PLAYER_1) then return "ScreenSMOnlineLogin" end
	if not IsSMOnlineLoggedIn(PLAYER_2) and GAMESTATE:IsPlayerEnabled(PLAYER_2) then return "ScreenSMOnlineLogin" end
	return "ScreenNetRoom"
end	

function ScreenSelectMusicPrevScreen()
	if GAMESTATE:GetEnv("Workout") then return "ScreenWorkoutMenu" end
	return ScreenTitleBranch()
end

function OptionsMenuAvailable()
	if GAMESTATE:IsExtraStage() or GAMESTATE:IsExtraStage2() then return false end
	if GAMESTATE:GetPlayMode()==PLAY_MODE_ONI then return false end
	return true
end

-- !NEW

function ScreenTitleBranch()
	-- Don't show the title menu (says "Press Start") if there are 0 credits
	-- and inserted and CoinMode is pay.
	if GAMESTATE:GetCoinsNeededToJoin() > GAMESTATE:GetCoins() then
		return THEME:GetMetric( "Common", "InitialScreen" )
	end

	if GAMESTATE:GetCoinMode() == COIN_MODE_HOME then return "ScreenTitleMenu" end
	return "ScreenTitleJoin"
end

function ScreenCautionBranch()
	if PREFSMAN:GetPreference("ShowCaution") then return "ScreenCaution" end
	return "ScreenSelectStyle"
end

function ScreenSelectGroupBranch()
	if PREFSMAN:GetPreference("ShowSelectGroup") then return "ScreenSelectGroup" end
	return GetScreenInstructions()
end

function SelectFirstOptionsScreen()
	if GAMESTATE:GetPlayMode() == PLAY_MODE_RAVE then return "ScreenRaveOptions" end
	return "ScreenPlayerOptions"
end

function ScreenPlayerOptionsNext()
	if SCREENMAN:GetTopScreen():GetGoToOptions() then
		return "ScreenSongOptions"
	else
		return "ScreenStage"
	end
end

function SelectEvaluationScreen()
	if IsNetConnected() then return "ScreenNetEvaluation" end
	local pm = GAMESTATE:GetPlayMode()
	if( GAMESTATE:GetMultiplayer() ) then return "ScreenEvaluationMultiplayer" end
	if( pm==PLAY_MODE_REGULAR )		then return "ScreenEvaluationStage" end
	if( pm==PLAY_MODE_NONSTOP )		then return "ScreenEvaluationNonstop" end
	if( pm==PLAY_MODE_ONI )			then return "ScreenEvaluationOni" end
	if( pm==PLAY_MODE_ENDLESS )		then return "ScreenEvaluationEndless" end
	if( pm==PLAY_MODE_RAVE )		then return "ScreenEvaluationRave" end
	if( pm==PLAY_MODE_BATTLE )		then return "ScreenEvaluationBattle" end
end

function GetTopScreenMetric( sElement )
	local sClass = SCREENMAN:GetTopScreen():GetName();
	return THEME:GetMetric( sClass, sElement )
end

function ScreenEvaluationExitBranch()
	if( IsNetSMOnline() ) then return "ScreenNetRoom" end
	if( IsNetConnected() ) then return "ScreenNetSelectMusic" end
	return "ScreenSelectMusic"
end

function ScreenBranchNetAfterEval()
	if IsNetSMOnline() then return "ScreenSMOnlineSelectMusic" end
	if IsNetConnected() then return "ScreenNetSelectMusic" end
	return "ScreenSelectMusic"
end	

function IsEventMode()
	return PREFSMAN:GetPreference( "EventMode" )
end

local function ShowScreenInstructions()
	if not PREFSMAN:GetPreference("ShowInstructions") then
		return false
	end

	if GAMESTATE:GetPlayMode() == PLAY_MODE_INVALID then
		Trace( "ShowScreenInstructions: called without PlayMode set" )
		return true
	end

	if GAMESTATE:GetPlayMode() ~= PLAY_MODE_REGULAR then
		return true
	end

	for pn = PLAYER_1,NUM_PLAYERS-1 do
		if GAMESTATE:GetPreferredDifficulty(pn) <= DIFFICULTY_EASY then
			return true
		end
	end

	return false
end

function GetScreenInstructions()
	if not ShowScreenInstructions() then
		return THEME:GetMetric("ScreenInstructions","NextScreen")
	else
		return "ScreenInstructions"
	end
end
