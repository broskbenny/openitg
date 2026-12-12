#include "global.h"
#include "CatalogXml.h"
#include "SongManager.h"
#include "RageLog.h"
#include "song.h"
#include "Steps.h"
#include "XmlFile.h"
#include "RageTimer.h"
#include "RageFile.h"
#include "RageFileDriverMemory.h"
#include "SongUtil.h"
#include "StepsUtil.h"
#include "CourseUtil.h"
#include "TrailUtil.h"
#include "GameState.h"
#include <set>
#include "GameManager.h"
#include "StyleUtil.h"
#include "Style.h"
#include "CommonMetrics.h"
#include "UnlockManager.h"
#include "arch/LoadingWindow/LoadingWindow.h"

#define SHOW_PLAY_MODE(pm)				THEME->GetMetricB("CatalogXml",ssprintf("ShowPlayMode%s",PlayModeToString(pm).c_str()))
#define SHOW_STYLE(ps)					THEME->GetMetricB("CatalogXml",ssprintf("ShowStyle%s",Capitalize((ps)->m_szName).c_str()))
#define INTERNET_RANKING_HOME_URL		THEME->GetMetric ("CatalogXml","InternetRankingHomeUrl")
#define INTERNET_RANKING_UPLOAD_URL		THEME->GetMetric ("CatalogXml","InternetRankingUploadUrl")
#define INTERNET_RANKING_VIEW_GUID_URL	THEME->GetMetric ("CatalogXml","InternetRankingViewGuidUrl")
#define PRODUCT_TITLE					THEME->GetMetric ("CatalogXml","ProductTitle")
#define FOOTER_TEXT						THEME->GetMetric ("CatalogXml","FooterText")
#define FOOTER_LINK						THEME->GetMetric ("CatalogXml","FooterLink")

const CString CATALOG_XML       = "Catalog.xml";
const CString CATALOG_XSL       = "Catalog.xsl";
const CString CATALOG_XML_FILE  = DATA_DIR + "Catalog.xml";


namespace {
class CatalogXmlBuild
{
public:
    XNode xml;
    const vector<StepsType> vStepsTypesToShow;
    const vector<Difficulty> difficulties;
    vector<CString> groups;
    vector<Song*> songs, groupSongs;
    vector<Course*> courses;
    XNode *totals, *songGroups, *stepGroups, *groupCount, *groupSteps, *stepCount;
    XNode *songList, *courseList;
    unsigned groupIndex, typeIndex, songIndex, courseIndex;
    int totalSongs, totalSteps, totalCourses, groupSongCount;
    int difficultyCounts[NUM_DIFFICULTIES];
    enum Phase { GROUP_START, GROUP_TYPE, GROUP_SONG, GROUP_TYPE_END,
                 GROUP_END, COUNT_COURSES, TOTALS_END, SONGS, COURSES, TYPES, DONE } phase;

    CatalogXmlBuild():
        vStepsTypesToShow(STEPS_TYPES_TO_SHOW.GetValue()),
        difficulties(DIFFICULTIES_TO_SHOW.GetValue()),
        groupIndex(0), typeIndex(0), songIndex(0), courseIndex(0),
        totalSongs(0), totalSteps(0), totalCourses(0), groupSongCount(0),
        phase(GROUP_START)
    {
        ASSERT(SONGMAN);
        ASSERT(UNLOCKMAN);
        xml.m_sName="Catalog";
        totals=xml.AppendChild("Totals");
        songGroups=totals->AppendChild("NumSongsByGroup");
        stepGroups=totals->AppendChild("NumStepsByGroup");
        SONGMAN->GetGroupNames(groups);
        songs=SONGMAN->GetAllSongs();
        SONGMAN->GetAllCourses(courses,false);
    }

    void AddSong(XNode *pNode, Song *pSong)
    {
			
			if( pSong->IsTutorial() )
				return;	// skip
			if( UNLOCKMAN->SongIsLocked(pSong) )
				return;	// skip

			SongID songID;
			songID.FromSong( pSong );

			XNode* pSongNode = songID.CreateNode();

			pNode->AppendChild( pSongNode );

			pSongNode->AppendChild( "MainTitle", pSong->GetDisplayMainTitle() );
			pSongNode->AppendChild( "SubTitle", pSong->GetDisplaySubTitle() );

			FOREACH_CONST( StepsType, vStepsTypesToShow, st )
			{
				FOREACH_CONST( Difficulty, DIFFICULTIES_TO_SHOW.GetValue(), dc )
				{
					Steps* pSteps = pSong->GetStepsByDifficulty( *st, *dc, false );	// no autogen
					if( pSteps == NULL )
						continue;	// skip
					if( UNLOCKMAN->StepsIsLocked(pSong,pSteps) )
						continue;	// skip

					StepsID stepsID;
					stepsID.FromSteps( pSteps );

					XNode* pStepsIDNode = stepsID.CreateNode();
					pSongNode->AppendChild( pStepsIDNode );
					
					pStepsIDNode->AppendChild( "Meter", pSteps->GetMeter() );
					pStepsIDNode->AppendChild( pSteps->GetRadarValues().CreateNode() );
				}
			}
    }

    void AddCourse(XNode *pNode, Course *pCourse)
    {

			// skip non-fixed courses.  We don't have any stable data for them other than 
			// the title.
			if( !pCourse->IsFixed() )
				return;
			if( UNLOCKMAN->CourseIsLocked(pCourse) )
				return;

			CourseID courseID;
			courseID.FromCourse( pCourse );

			XNode* pCourseNode = courseID.CreateNode();

			pNode->AppendChild( pCourseNode );

			pCourseNode->AppendChild( "MainTitle", pCourse->GetDisplayMainTitle() );
			pCourseNode->AppendChild( "SubTitle", pCourse->GetDisplaySubTitle() );
			pCourseNode->AppendChild( "HasMods", pCourse->HasMods() );

			const vector<CourseDifficulty> &vDiffs = COURSE_DIFFICULTIES_TO_SHOW.GetValue();

			FOREACH_CONST( StepsType, vStepsTypesToShow, st )
			{
				FOREACH_CONST( CourseDifficulty, vDiffs, dc )
				{
					Trail *pTrail = pCourse->GetTrail( *st, *dc );
					if( pTrail == NULL )
						continue;
					if( !pTrail->m_vEntries.size() )
						continue;
					
					TrailID trailID;
					trailID.FromTrail( pTrail );

					XNode* pTrailIDNode = trailID.CreateNode();
					pCourseNode->AppendChild( pTrailIDNode );
					
					pTrailIDNode->AppendChild( "Meter", pTrail->GetMeter() );
					pTrailIDNode->AppendChild( pTrail->GetRadarValues().CreateNode() );
				}
			}
    }

    void AddTypes()
    {
	{
		XNode* pNode = xml.AppendChild( "Types" );

		{
			XNode* pNode2 = pNode->AppendChild( "Difficulty" );
			FOREACH_CONST( Difficulty, DIFFICULTIES_TO_SHOW.GetValue(), iter )
			{
				XNode* pNode3 = pNode2->AppendChild( "Difficulty", DifficultyToString(*iter) );
				pNode3->AppendAttr( "DisplayAs", DifficultyToThemedString(*iter) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "CourseDifficulty" );
			FOREACH_CONST( CourseDifficulty, COURSE_DIFFICULTIES_TO_SHOW.GetValue(), iter )
			{
				XNode* pNode3 = pNode2->AppendChild( "CourseDifficulty", CourseDifficultyToString(*iter) );
				pNode3->AppendAttr( "DisplayAs", CourseDifficultyToThemedString(*iter) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "StepsType" );
			FOREACH_CONST( StepsType, vStepsTypesToShow, iter )
			{
				XNode* pNode3 = pNode2->AppendChild( "StepsType", GAMEMAN->StepsTypeToString(*iter) );
				pNode3->AppendAttr( "DisplayAs", GAMEMAN->StepsTypeToThemedString(*iter) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "PlayMode" );
			FOREACH_PlayMode( pm )
			{
				if( !SHOW_PLAY_MODE(pm) )
					continue;
				XNode* pNode3 = pNode2->AppendChild( "PlayMode", PlayModeToString(pm) );
				pNode3->AppendAttr( "DisplayAs", PlayModeToThemedString(pm) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "Style" );
			vector<const Style*> vpStyle;
			GAMEMAN->GetStylesForGame( GAMESTATE->m_pCurGame, vpStyle );
			FOREACH( const Style*, vpStyle, pStyle )
			{
				if( !SHOW_STYLE(*pStyle) )
					continue;
				StyleID sID;
				sID.FromStyle( (*pStyle) );
				XNode* pNode3 = pNode2->AppendChild( sID.CreateNode() );
				pNode3->AppendAttr( "DisplayAs", GAMEMAN->StyleToThemedString(*pStyle) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "Meter" );
			for( int i=MIN_METER; i<=MAX_METER; i++ )
			{
				XNode* pNode3 = pNode2->AppendChild( "Meter", ssprintf("Meter%d",i) );
				pNode3->AppendAttr( "DisplayAs", ssprintf("%d",i) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "Grade" );
			FOREACH_UsedGrade( g )
			{
				XNode* pNode3 = pNode2->AppendChild( "Grade", GradeToString(g) );
				pNode3->AppendAttr( "DisplayAs", GradeToThemedString(g) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "TapNoteScore" );
			FOREACH_TapNoteScore( tns )
			{
				XNode* pNode3 = pNode2->AppendChild( "TapNoteScore", TapNoteScoreToString(tns) );
				pNode3->AppendAttr( "DisplayAs", TapNoteScoreToThemedString(tns) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "HoldNoteScore" );
			FOREACH_HoldNoteScore( hns )
			{
				XNode* pNode3 = pNode2->AppendChild( "HoldNoteScore", HoldNoteScoreToString(hns) );
				pNode3->AppendAttr( "DisplayAs", HoldNoteScoreToThemedString(hns) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "RadarValue" );
			FOREACH_RadarCategory( rc )
			{
				XNode* pNode3 = pNode2->AppendChild( "RadarValue", RadarCategoryToString(rc) );
				pNode3->AppendAttr( "DisplayAs", RadarCategoryToThemedString(rc) );
			}
		}

		{
			XNode* pNode2 = pNode->AppendChild( "Modifier" );
			vector<CString> modifiers;
			THEME->GetModifierNames( modifiers );
			FOREACH_CONST( CString, modifiers, iter )
			{
				PlayerOptions po;
				CString s = *iter;
				po.FromString( s, false );
				vector<CString> v;
				po.GetThemedMods( v );
				if( v.empty() )
					continue;
				XNode* pNode3 = pNode2->AppendChild( "Modifier", *iter );
				pNode3->AppendAttr( "DisplayAs", join(" ",v) );
			}
		}
	}

	xml.AppendChild( "InternetRankingHomeUrl", INTERNET_RANKING_HOME_URL );
	xml.AppendChild( "InternetRankingUploadUrl", INTERNET_RANKING_UPLOAD_URL );
	xml.AppendChild( "InternetRankingViewGuidUrl", INTERNET_RANKING_VIEW_GUID_URL );
	xml.AppendChild( "ProductTitle", PRODUCT_TITLE );
	xml.AppendChild( "FooterText", FOOTER_TEXT );
	xml.AppendChild( "FooterLink", FOOTER_LINK );

    }

    // One bounded unit; all accesses to native song, unlock and theme
    // state stay on the game thread. Native desktop uses the same builder.
    void Step()
    {
        switch(phase) {
        case GROUP_START:
            if(groupIndex==groups.size()) { phase=COUNT_COURSES; break; }
            groupCount=songGroups->AppendChild("Group");
            groupCount->AppendAttr("Name",groups[groupIndex]);
            groupSteps=stepGroups->AppendChild("Group");
            groupSteps->AppendAttr("Name",groups[groupIndex]);
            groupSongs.clear();
            SONGMAN->GetSongs(groupSongs,groups[groupIndex]);
            groupSongCount=0; typeIndex=0;
            phase=GROUP_TYPE;
            break;
        case GROUP_TYPE:
            if(typeIndex==vStepsTypesToShow.size()) { phase=GROUP_END; break; }
            stepCount=groupSteps->AppendChild("StepsType");
            stepCount->AppendAttr("StepsType",GAMEMAN->StepsTypeToString(vStepsTypesToShow[typeIndex]));
            ZERO(difficultyCounts);
            songIndex=0; phase=GROUP_SONG;
            break;
        case GROUP_SONG: {
            if(songIndex==groupSongs.size()) { phase=GROUP_TYPE_END; break; }
            Song *pSong=groupSongs[songIndex++];
            if(pSong->IsTutorial() || UNLOCKMAN->SongIsLocked(pSong))break;
            // Keep the original per-steps-type totals semantics.
            ++totalSongs; ++groupSongCount;
            FOREACH_CONST(Difficulty,difficulties,dc) {
                Steps *pSteps=pSong->GetStepsByDifficulty(vStepsTypesToShow[typeIndex],*dc,false);
                if(!pSteps || UNLOCKMAN->StepsIsLocked(pSong,pSteps))continue;
                ++totalSteps;
                ++difficultyCounts[pSteps->GetDifficulty()];
            }
            break;
        }
        case GROUP_TYPE_END:
            FOREACH_Difficulty(dc)
                stepCount->AppendChild(DifficultyToString(dc),difficultyCounts[dc]);
            ++typeIndex; phase=GROUP_TYPE;
            break;
        case GROUP_END:
            groupCount->AppendAttr("Num",groupSongCount);
            ++groupIndex; phase=GROUP_START;
            break;
        case COUNT_COURSES:
            if(courseIndex==courses.size()) { phase=TOTALS_END; break; }
            if(courses[courseIndex]->IsFixed() && !UNLOCKMAN->CourseIsLocked(courses[courseIndex]))
                ++totalCourses;
            ++courseIndex;
            break;
        case TOTALS_END: {
            int unlockedSongs=0,unlockedSteps=0,unlockedCourses=0;
            FOREACH_CONST(UnlockEntry,UNLOCKMAN->m_UnlockEntries,e) {
                if(e->IsLocked())continue;
                switch(e->m_Type) {
                case UnlockEntry::TYPE_SONG: ++unlockedSongs; break;
                case UnlockEntry::TYPE_STEPS: ++unlockedSteps; break;
                case UnlockEntry::TYPE_COURSE: ++unlockedCourses; break;
                }
            }
            totals->AppendChild("TotalSongs",totalSongs);
            totals->AppendChild("TotalSteps",totalSteps);
            totals->AppendChild("TotalCourses",totalCourses);
            totals->AppendChild("NumUnlockedSongs",unlockedSongs);
            totals->AppendChild("NumUnlockedSteps",unlockedSteps);
            totals->AppendChild("NumUnlockedCourses",unlockedCourses);
            songList=xml.AppendChild("Songs");
            songIndex=0; phase=SONGS;
            break;
        }
        case SONGS:
            if(songIndex< songs.size())AddSong(songList,songs[songIndex++]);
            else { courseList=xml.AppendChild("Courses");courseIndex=0;phase=COURSES; }
            break;
        case COURSES:
            if(courseIndex<courses.size())AddCourse(courseList,courses[courseIndex++]);
            else phase=TYPES;
            break;
        case TYPES: AddTypes(); phase=DONE; break;
        case DONE: break;
        }
    }
};

#ifdef __EMSCRIPTEN__
// Walk the same sorted DOM used by XNode::GetXML, without serializing
// or destroying thousands of nodes in one frame. Preserve the existing
// escaping, stylesheet, CRLF formatting and empty-node representation.
class BrowserCatalogXml
{
    struct Visit {
        XNode *node;
        bool opened;
        Visit(XNode *n):node(n),opened(false){}
    };
    CatalogXmlBuild build;
    RageFileObjMem output;
    DISP_OPT options;
    vector<Visit> stack;
    bool started, failed;

    void Pop()
    {
        XNode *node=stack.back().node;
        stack.pop_back();
        if(!stack.empty()) {
            XNode *parent=stack.back().node;
            ASSERT(parent->m_childs.begin()->second==node);
            parent->m_childs.erase(parent->m_childs.begin());
            delete node;
        }
    }

    bool Write(const CString &s) { return output.Write(s)!=-1; }
    void SerializeStep()
    {
        Visit &v=stack.back();
        XNode *node=v.node;
        if(!v.opened) {
            if(node->m_childs.empty()) {
                failed=!node->GetXML(output,&options);
                Pop();
                return;
            }
            failed=!Write("\r\n<"+node->m_sName);
            if(!node->m_attrs.empty())failed=failed||!Write(" ");
            FOREACH_CONST_Attr(node,a)
                failed=failed||!a->GetXML(output,&options);
            failed=failed||!Write(">");
            v.opened=true;
        } else if(!node->m_childs.empty()) {
            stack.push_back(Visit(node->m_childs.begin()->second));
        } else {
            if(!node->m_sValue.empty())
                failed=!Write("\r\n"+options.entitys->Entity2Ref(node->m_sValue));
            failed=failed||!Write("\r\n</"+node->m_sName+">");
            Pop();
        }
    }

public:
    BrowserCatalogXml():started(false),failed(false)
    {
        options.stylesheet=CATALOG_XSL;
        options.write_tabs=false;
    }

    bool Advance()
    {
        RageTimer budget;
        // Limit both elapsed native CPU time and operation count.
        for(unsigned n=0;n<512 && (n==0 || budget.Ago()<0.003f);++n) {
            if(build.phase!=CatalogXmlBuild::DONE) { build.Step();continue; }
            if(!started) {
                started=true;
                failed=output.PutLine("<?xml version=\"1.0\" encoding=\"UTF-8\" ?>")==-1 ||
                    output.PutLine("<?xml-stylesheet type=\"text/xsl\" href=\""+CATALOG_XSL+"\"?>")==-1;
                stack.push_back(Visit(&build.xml));
            }
            if(!failed && !stack.empty()) { SerializeStep();continue; }
            // Publish only the completed document, never a partial file
            // while a frame yields or the user exits.
            if(!failed && output.Flush()!=-1) {
                RageFile file;
                const CString &data=output.GetString();
                if(file.Open(CATALOG_XML_FILE,RageFile::WRITE) &&
                    file.Write(data)!=-1 && file.Flush()!=-1) {
                    LOG->Trace("Done.");
                    return true;
                }
            }
            LOG->Warn("Could not save catalog XML");
            return true;
        }
        return false;
    }
};
static BrowserCatalogXml *browserCatalogXml=NULL;
#endif
} // namespace

void SaveCatalogXml( LoadingWindow *loading_window )
{
    if(loading_window)loading_window->SetText("Saving Catalog.xml ...");
    LOG->Trace("Writing %s ...",CATALOG_XML_FILE.c_str());
    CatalogXmlBuild build;
    while(build.phase!=CatalogXmlBuild::DONE)build.Step();
    DISP_OPT opts;
    opts.stylesheet=CATALOG_XSL;
    opts.write_tabs=false;
    build.xml.SaveToFile(CATALOG_XML_FILE,&opts);
    LOG->Trace("Done.");
}

#ifdef __EMSCRIPTEN__
bool AdvanceBrowserCatalogXml()
{
    if(!browserCatalogXml) {
        LOG->Trace("Writing %s ...",CATALOG_XML_FILE.c_str());
        browserCatalogXml=new BrowserCatalogXml;
    }
    if(!browserCatalogXml->Advance())return false;
    delete browserCatalogXml;browserCatalogXml=NULL;
    return true;
}
void CancelBrowserCatalogXml()
{
    delete browserCatalogXml;browserCatalogXml=NULL;
}
#endif

/*
 * (c) 2004 Chris Danford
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
