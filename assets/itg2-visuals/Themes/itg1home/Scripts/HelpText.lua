function GetScreenSelectMusicHelpText()
	local text = { THEME:GetString("ScreenSelectMusic", "HelpTextNormal") }

	if DifficultyChangingIsAvailable() then
		table.insert( text, THEME:GetString("ScreenSelectMusic", "DifficultyChangingAvailableHelpTextAppend") )
	end

	if ModeMenuAvailable() then
		table.insert( text, THEME:GetString("ScreenSelectMusic", "SortMenuAvailableHelpTextAppend") )
	end

	if IsPlayingWorkout() and IsHomeMode() then
		table.insert( text, THEME:GetString("ScreenSelectMusic", "WorkoutHelpTextAppend") )
	end

	return text
end

function GetEvaluationHelpText()
	local text = { THEME:GetString( "ScreenEvaluation", "HelpTextNormal" ) }

	if PROFILEMAN:IsPersistentProfile(PLAYER_1) or PROFILEMAN:IsPersistentProfile(PLAYER_2) then
		if SelectButtonAvailable() then
			table.insert( text, THEME:GetString( "ScreenEvaluation", "TakeScreenshotHelpTextAppend" ) )
		else
			table.insert( text, THEME:GetString( "ScreenEvaluation", "TakeScreenshotNoSelectHelpTextAppend" ) )
		end
	end

	return text
end

-- We want to display different help text depending on whether any high scores were made.
function GetScreenNameEntryTraditionalHelpText()
	if GAMESTATE:AnyPlayerHasRankingFeats() then 
		return { THEME:GetString("ScreenNameEntryTraditional","HelpTextHasHighScores") }
	else
		return { THEME:GetString("ScreenNameEntryTraditional","HelpTextNoHighScores") }
	end
end

