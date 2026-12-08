#include "global.h"
#include "Model.h"
#include "RageMath.h"
#include "RageDisplay.h"
#include "IniFile.h"
#include "RageFile.h"
#include "ActorUtil.h"
#include <cerrno>
#include "ModelManager.h"
#include "Foreach.h"
#include "RageLog.h"
#include <cmath>

// lua start
LUA_REGISTER_CLASS( Model )
// lua end

REGISTER_ACTOR_CLASS( Model )

const float FRAMES_PER_SECOND = 30;
const CString DEFAULT_ANIMATION_NAME = "default";

Model::Model ()
{
	m_bTextureWrapping = true;
	SetUseZBuffer( true );
	SetCullMode( CULL_BACK );
	m_pGeometry = NULL;
	m_pCurAnimation = NULL;
	m_bRevertToDefaultAnimation = false;
	m_fDefaultAnimationRate = 1;
	m_fCurAnimationRate = 1;
	m_pTempGeometry = NULL;
    m_bBindPoseReady = false;
}

Model::~Model ()
{
	Clear ();
}

void Model::Clear ()
{
	if( m_pGeometry )
	{
		MODELMAN->UnloadModel( m_pGeometry );
		m_pGeometry = NULL;
	}
	m_vpBones.clear();
    m_bBindPoseReady=false;
    m_vBindNames.clear();
    m_vBindInverse.clear();
    m_vSkinMatrices.clear();
    m_vBindToAnimation.clear();
    m_vBoneParents.clear();
    m_vBoneOrder.clear();
	m_Materials.clear();
	m_mapNameToAnimation.clear();
	m_pCurAnimation = NULL;

	if( m_pTempGeometry )
    {
		DISPLAY->DeleteCompiledGeometry( m_pTempGeometry );
        m_pTempGeometry = NULL;
    }
    m_vTempMeshes.clear();
}

void Model::Load( CString sFile )
{
	if( sFile == "" ) return;

	CString sExt = GetExtension(sFile);
	sExt.MakeLower();
	if( sExt=="txt" )
		LoadMilkshapeAscii( sFile );
	else if( sExt=="model" )
		LoadFromModelFile( sFile );
}

#define THROW RageException::Throw( "Parse error in \"%s\" at line %d: '%s'", sPath.c_str(), iLineNum, sLine.c_str() )

void Model::LoadFromModelFile( CString sPath )
{
	Clear();

	IniFile ini;
	if( !ini.ReadFile( sPath ) )
		RageException::Throw( "Model::LoadFromModelFile: Could not open \"%s\": %s", sPath.c_str(), ini.GetError().c_str() );

	CString sDir = Dirname( sPath );

	CString sMeshes, sMaterials, sBones;
	if( !ini.GetValue( "Model", "Meshes", sMeshes ) )
		RageException::Throw( "The model file '%s' is missing the value [Model] Meshes.", sPath.c_str() );
	if( !ini.GetValue( "Model", "Materials", sMaterials ) )
		RageException::Throw( "The model file '%s' is missing the value [Model] Materials.", sPath.c_str() );
	if( !ini.GetValue( "Model", "Bones", sBones ) )
		RageException::Throw( "The model file '%s' is missing the value [Model] Bones.", sPath.c_str() );

	sMeshes = sDir+sMeshes;
	sMaterials = sDir+sMaterials;
	sBones = sDir+sBones;

	CollapsePath( sMeshes );
	CollapsePath( sMaterials );
	CollapsePath( sBones );

	LoadPieces( sMeshes, sMaterials, sBones );
}

void Model::LoadMilkshapeAscii( CString sPath )
{
	LoadPieces( sPath, sPath, sPath );
}

void Model::LoadPieces( CString sMeshesPath, CString sMaterialsPath, CString sBonesPath )
{
	Clear();

	// TRICKY: Load materials before geometry so we can figure out whether the materials require normals.
	
	LoadMaterialsFromMilkshapeAscii( sMaterialsPath );

	ASSERT( m_pGeometry == NULL );
	m_pGeometry = MODELMAN->LoadMilkshapeAscii( sMeshesPath, this->MaterialsNeedNormals() );

	/* Validate material indices. */
	for( unsigned i = 0; i < m_pGeometry->m_Meshes.size(); ++i )
	{
		const msMesh *pMesh = &m_pGeometry->m_Meshes[i];
		
		if( pMesh->nMaterialIndex >= (int) m_Materials.size() )
			RageException::Throw( "Model \"%s\" mesh \"%s\" references material index %i, but there are only %i materials",
				sMeshesPath.c_str(), pMesh->szName, pMesh->nMaterialIndex, m_Materials.size() );
	}

	//
    // Allocate the per-instance geometry before evaluating the first pose.
	//
	if( m_pGeometry->HasAnyPerVertexBones() )
	{
		m_vTempMeshes = m_pGeometry->m_Meshes;
		m_pTempGeometry = DISPLAY->CreateCompiledGeometry();
		m_pTempGeometry->Set( m_vTempMeshes, this->MaterialsNeedNormals() );
	}
    if (LoadMilkshapeAsciiBones(DEFAULT_ANIMATION_NAME,sBonesPath))
        PlayAnimation(DEFAULT_ANIMATION_NAME);
}

void Model::LoadFromNode( const CString& sDir, const XNode* pNode )
{
	Actor::LoadFromNode( sDir, pNode );

	CString s1, s2, s3;
	pNode->GetAttrValue( "Meshes", s1 );
	pNode->GetAttrValue( "Materials", s2 );
	pNode->GetAttrValue( "Bones", s3 );
	if( !s1.empty() || !s2.empty() || !s3.empty() )
	{
		ASSERT( !s1.empty() && !s2.empty() && !s3.empty() );
		LoadPieces( sDir+s1, sDir+s2, sDir+s3 );
	}
}


void Model::LoadMaterialsFromMilkshapeAscii( CString sPath )
{
	FixSlashesInPlace(sPath);
	const CString sDir = Dirname( sPath );

	RageFile f;
	if( !f.Open( sPath ) )
		RageException::Throw( "Model::LoadMilkshapeAscii Could not open \"%s\": %s", sPath.c_str(), f.GetError().c_str() );

	CString sLine;
	int iLineNum = 0;

    while( f.GetLine( sLine ) > 0 )
    {
		iLineNum++;

        if (!strncmp (sLine, "//", 2))
            continue;

        int nFrame;
        if (sscanf (sLine, "Frames: %d", &nFrame) == 1)
        {
			// ignore
			// m_pModel->nTotalFrames = nFrame;
        }
        if (sscanf (sLine, "Frame: %d", &nFrame) == 1)
        {
			// ignore
			// m_pModel->nFrame = nFrame;
        }


        //
        // materials
        //
        int nNumMaterials = 0;
        if (sscanf (sLine, "Materials: %d", &nNumMaterials) == 1)
        {
            m_Materials.resize( nNumMaterials );
      
            char szName[256];

            for (int i = 0; i < nNumMaterials; i++)
            {
				msMaterial& Material = m_Materials[i];

                // name
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                if (sscanf (sLine, "\"%[^\"]\"", szName) != 1)
					THROW;
                Material.sName = szName;

                // ambient
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                RageVector4 Ambient;
                if (sscanf (sLine, "%f %f %f %f", &Ambient[0], &Ambient[1], &Ambient[2], &Ambient[3]) != 4)
					THROW;
                memcpy( &Material.Ambient, &Ambient, sizeof(Material.Ambient) );

                // diffuse
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                RageVector4 Diffuse;
                if (sscanf (sLine, "%f %f %f %f", &Diffuse[0], &Diffuse[1], &Diffuse[2], &Diffuse[3]) != 4)
					THROW;
                memcpy( &Material.Diffuse, &Diffuse, sizeof(Material.Diffuse) );

                // specular
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                RageVector4 Specular;
                if (sscanf (sLine, "%f %f %f %f", &Specular[0], &Specular[1], &Specular[2], &Specular[3]) != 4)
					THROW;
                memcpy( &Material.Specular, &Specular, sizeof(Material.Specular) );

                // emissive
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                RageVector4 Emissive;
                if (sscanf (sLine, "%f %f %f %f", &Emissive[0], &Emissive[1], &Emissive[2], &Emissive[3]) != 4)
					THROW;
                memcpy( &Material.Emissive, &Emissive, sizeof(Material.Emissive) );

                // shininess
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
				char *p;
                float fShininess = strtof( sLine, &p );
                if ( p == sLine )
					THROW;
                Material.fShininess = fShininess;

                // transparency
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                float fTransparency = strtof( sLine, &p );
                if ( p == sLine )
					THROW;
                Material.fTransparency = fTransparency;

                // diffuse texture
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                strcpy (szName, "");
                sscanf (sLine, "\"%[^\"]\"", szName);
                CString sDiffuseTexture = szName;

				if( sDiffuseTexture != "" )
				{
					CString sTexturePath = sDir + sDiffuseTexture;
					FixSlashesInPlace( sTexturePath );
					CollapsePath( sTexturePath );
					if( IsAFile(sTexturePath) )
						Material.diffuse.Load( sTexturePath );
					else
					{
						CString sError = ssprintf( "'%s' references a texture '%s' that does not exist", sPath.c_str(), sTexturePath.c_str() );
						RageException::Throw( sError );
					}
				}

                // alpha texture
			    if( f.GetLine( sLine ) <= 0 )
					THROW;
                strcpy (szName, "");
                sscanf (sLine, "\"%[^\"]\"", szName);
				CString sAlphaTexture = szName;

				if( sAlphaTexture != "" )
				{
					CString sTexturePath = sDir + sAlphaTexture;
					FixSlashesInPlace( sTexturePath );
					CollapsePath( sTexturePath );
					if( IsAFile(sTexturePath) )
						Material.alpha.Load( sTexturePath );
					else
					{
						CString sError = ssprintf( "'%s' references a texture '%s' that does not exist", sPath.c_str(), sTexturePath.c_str() );
						RageException::Throw( sError );
					}
				}
            }
        }
    }

	f.Close();
}

bool Model::LoadMilkshapeAsciiBones( CString sAniName, CString sPath )
{
	m_mapNameToAnimation[sAniName] = msAnimation();
	msAnimation &Animation = m_mapNameToAnimation[sAniName];

	if( Animation.LoadMilkshapeAsciiBones( sAniName, sPath ) )
	{
		m_mapNameToAnimation.erase( sAniName );
		return false;
	}

	return true;
}

bool Model::EarlyAbortDraw()
{
	return m_pGeometry == NULL || m_pGeometry->m_Meshes.empty();
}

void Model::DrawCelShaded()
{
	this->SetGlow(RageColor(0,0,0,1));
	this->SetDiffuseAlpha(0);
	DISPLAY->SetPolygonMode( POLYGON_LINE );
	DISPLAY->SetLineWidth( 4 );
	this->SetZWrite( false );
	this->Draw();
	this->SetDiffuseAlpha(1);
	this->SetGlow(RageColor(1,1,1,0));
	DISPLAY->SetPolygonMode( POLYGON_FILL );
	this->SetZWrite( true );
	this->Draw();
}

void Model::DrawPrimitives()
{
	Actor::SetGlobalRenderStates();	// set Actor-specified render states

	/* Don't if we're fully transparent */
	if( m_pTempState->diffuse[0].a < 0.001f && m_pTempState->glow.a < 0.001f )
		return;

	DISPLAY->Scale( 1, -1, 1 );	// flip Y so positive is up

	//////////////////////
	// render the diffuse pass
	//////////////////////
	if( m_pTempState->diffuse[0].a > 0 )
	{
		DISPLAY->SetTextureModeModulate();

		for( unsigned i = 0; i < m_pGeometry->m_Meshes.size(); ++i )
		{
			const msMesh *pMesh = &m_pGeometry->m_Meshes[i];


			if( pMesh->nMaterialIndex != -1 )	// has a material
			{
				// apply material
				msMaterial& mat = m_Materials[ pMesh->nMaterialIndex ];
				
				RageColor Emissive = mat.Emissive;
				RageColor Ambient = mat.Ambient;
				RageColor Diffuse = mat.Diffuse;
				
				Emissive *= m_pTempState->diffuse[0];
				Ambient *= m_pTempState->diffuse[0];
				Diffuse *= m_pTempState->diffuse[0];

				DISPLAY->SetMaterial( Emissive, Ambient, Diffuse, mat.Specular, mat.fShininess );

				RageVector2 vTexTranslate = mat.diffuse.GetTextureTranslate();
				if( vTexTranslate.x != 0  ||  vTexTranslate.y != 0 )
				{
					DISPLAY->TexturePushMatrix();
					DISPLAY->TextureTranslate( vTexTranslate.x, vTexTranslate.y, 0 );
				}

				/* There's some common code that could be folded out here, but it seems
				 * clearer to keep it separate. */
				if( DISPLAY->GetNumTextureUnits() < 2 )
				{
					// render the diffuse texture
					DISPLAY->SetTexture( 0, mat.diffuse.GetCurrentTexture() );
					Actor::SetTextureRenderStates();	// set Actor-specified render states
					DISPLAY->SetSphereEnvironmentMapping( mat.diffuse.m_bSphereMapped );
					DrawMesh( i );
				
					// render the additive texture
					if( mat.alpha.GetCurrentTexture() )
					{
						DISPLAY->SetTexture( 0, mat.alpha.GetCurrentTexture() );
						Actor::SetTextureRenderStates();	// set Actor-specified render states

						DISPLAY->SetSphereEnvironmentMapping( mat.alpha.m_bSphereMapped );
						// UGLY:  This overrides the Actor's BlendMode
						DISPLAY->SetBlendMode( BLEND_ADD );
						DISPLAY->SetTextureFiltering( true );
						DrawMesh( i );
					}
				}
				else
				{
					// render the diffuse texture with texture unit 1
					DISPLAY->SetTexture( 0, mat.diffuse.GetCurrentTexture() );
					Actor::SetTextureRenderStates();	// set Actor-specified render states
					DISPLAY->SetSphereEnvironmentMapping( mat.diffuse.m_bSphereMapped );
					
					// render the additive texture with texture unit 2
					if( mat.alpha.GetCurrentTexture() )
					{
						DISPLAY->SetTexture( 1, mat.alpha.GetCurrentTexture() );
						Actor::SetTextureRenderStates();	// set Actor-specified render states
						DISPLAY->SetSphereEnvironmentMapping( mat.alpha.m_bSphereMapped );
						DISPLAY->SetTextureModeAdd();
						DISPLAY->SetTextureFiltering( true );
					}
					else
					{
						DISPLAY->SetTexture( 1, NULL );

						// set current texture back to 0 or else texture transform applied above 
						// isn't used.  Why?!?
						DISPLAY->SetTexture( 0, mat.diffuse.GetCurrentTexture() );
					}

					/* go */
					DrawMesh( i );

					// Turn off Environment mapping on tex unit 0.  Is there a better way to reset?
					DISPLAY->SetTexture( 0, NULL );
					DISPLAY->SetSphereEnvironmentMapping( 0 );
				}

				if( vTexTranslate.x != 0  ||  vTexTranslate.y != 0 )
					DISPLAY->TexturePopMatrix();
			}
			else
			{
				static const RageColor emissive( 0,0,0,0 );
				static const RageColor ambient( 0.2f,0.2f,0.2f,1 );
				static const RageColor diffuse( 0.7f,0.7f,0.7f,1 );
				static const RageColor specular( 0.2f,0.2f,0.2f,1 );
				static const float shininess = 1;
				DISPLAY->SetMaterial( emissive, ambient * m_pTempState->diffuse[0],
                    diffuse * m_pTempState->diffuse[0], specular, shininess );
				DISPLAY->ClearAllTextures();
				DISPLAY->SetSphereEnvironmentMapping( false );
				DrawMesh( i );
			}

			DISPLAY->SetSphereEnvironmentMapping( false );
			DISPLAY->SetBlendMode( m_BlendMode );
		}
	}

	//////////////////////
	// render the glow pass
	//////////////////////
	if( m_pTempState->glow.a > 0.0001f )
	{
		DISPLAY->SetTextureModeGlow();

		for( unsigned i = 0; i < m_pGeometry->m_Meshes.size(); ++i )
		{
			const msMesh *pMesh = &m_pGeometry->m_Meshes[i];

			// apply material
			RageColor emissive = RageColor(0,0,0,0);
			//RageColor ambient = m_pTempState->glow;
			RageColor ambient = RageColor(0,0,0,0);
			RageColor diffuse = m_pTempState->glow;
			//RageColor diffuse = RageColor(0,0,0,0);
			RageColor specular = RageColor(0,0,0,0);
			float shininess = 1;

			DISPLAY->SetMaterial( emissive, ambient, diffuse, specular, shininess );
			DISPLAY->ClearAllTextures();

			if( pMesh->nMaterialIndex != -1 )
			{
				msMaterial& mat = m_Materials[ pMesh->nMaterialIndex ];
				DISPLAY->SetTexture( 0, mat.diffuse.GetCurrentTexture() );
				Actor::SetTextureRenderStates();	// set Actor-specified render states
			}
			else
			{
			}

			DrawMesh( i );
		}
	}
}

void Model::DrawMesh( int i ) const
{
	const msMesh *pMesh = &m_pGeometry->m_Meshes[i];

	// apply mesh-specific bone (if any)
	if( pMesh->nBoneIndex != -1 )
	{
		DISPLAY->PushMatrix();

		const RageMatrix &mat = m_vSkinMatrices[pMesh->nBoneIndex];
		DISPLAY->PreMultMatrix( mat );
	}

	// Draw it
	const RageCompiledGeometry* TempGeometry = m_pTempGeometry ? m_pTempGeometry : m_pGeometry->m_pCompiledGeometry;
	DISPLAY->DrawCompiledGeometry( TempGeometry, i, m_pGeometry->m_Meshes );

	if( pMesh->nBoneIndex != -1 )
		DISPLAY->PopMatrix();
}

void Model::SetDefaultAnimation( CString sAnimation, float fPlayRate )
{
	m_sDefaultAnimation = sAnimation;
	m_fDefaultAnimationRate = fPlayRate;
}

// Parent-first order is required for both rest and animated transforms.
static void BuildBoneOrder(const msAnimation& animation,vector<int>& parents,vector<int>& order)
{
    const int count=animation.Bones.size();
    parents.resize(count);
    order.clear();
    vector<bool> done(count,false);
    for (int i=0;i<count;++i)
    {
        const msBone& bone=animation.Bones[i];
        if (!bone.szName[0] || animation.FindBoneByName(bone.szName)!=i)
            RageException::Throw("Empty or duplicate model bone name '%s'",bone.szName);
        parents[i]=bone.szParentName[0]?animation.FindBoneByName(bone.szParentName):-1;
        if (bone.szParentName[0] && parents[i]<0)
            RageException::Throw("Model bone '%s' has unknown parent '%s'",bone.szName,bone.szParentName);
    }
    while (int(order.size())<count)
    {
        const size_t before=order.size();
        for (int i=0;i<count;++i)
            if (!done[i] && (parents[i]<0 || done[parents[i]]))
            {
                order.push_back(i);
                done[i]=true;
            }
        if (before==order.size())
            RageException::Throw("Cyclic model bone hierarchy");
    }
}

// The rest transform is rigid (rotation + translation). Transpose only
// the rotation, then transform the negative translation by that inverse.
static RageMatrix InverseBindMatrix(const RageMatrix& absolute)
{
    RageMatrix inv;
    RageMatrixIdentity(&inv);
    for (int r=0;r<3;++r)
        for (int c=0;c<3;++c)
            inv.m[r][c]=absolute.m[c][r];
    const RageVector3 negative(-absolute.m[3][0],-absolute.m[3][1],-absolute.m[3][2]);
    RageVector3 offset;
    RageVec3TransformNormal(&offset,&negative,&inv);
    inv.m[3][0]=offset.x; inv.m[3][1]=offset.y; inv.m[3][2]=offset.z;
    return inv;
}

void Model::PlayAnimation( CString sAniName, float fPlayRate )
{
    const auto found=m_mapNameToAnimation.find(sAniName);
    if (!m_pGeometry || found==m_mapNameToAnimation.end())
        return;
    const msAnimation* next=&found->second;
    m_fCurFrame=0;
    m_fCurAnimationRate=fPlayRate;

    if (m_pCurAnimation!=next || !m_bBindPoseReady)
    {
        BuildBoneOrder(*next,m_vBoneParents,m_vBoneOrder);
        m_vpBones.resize(next->Bones.size());
        for (int i : m_vBoneOrder)
        {
            const msBone& bone=next->Bones[i];
            myBone_t& transform=m_vpBones[i];
            RageMatrixAngles(&transform.mRelative,bone.Rotation);
            transform.mRelative.m[3][0]=bone.Position.x;
            transform.mRelative.m[3][1]=bone.Position.y;
            transform.mRelative.m[3][2]=bone.Position.z;
            const int parent=m_vBoneParents[i];
            if (parent<0)
                transform.mAbsolute=transform.mRelative;
            else
                RageMatrixMultiply(&transform.mAbsolute,&m_vpBones[parent].mAbsolute,&transform.mRelative);
        }

        // Capture the original mesh's bind skeleton only once, not every
        // time an animation changes or a second actor loads the same mesh.
        if (!m_bBindPoseReady)
        {
            m_vBindNames.resize(next->Bones.size());
            m_vBindInverse.resize(next->Bones.size());
            for (unsigned i=0;i<next->Bones.size();++i)
            {
                m_vBindNames[i]=next->Bones[i].szName;
                m_vBindInverse[i]=InverseBindMatrix(m_vpBones[i].mAbsolute);
            }
            m_vSkinMatrices.resize(m_vBindInverse.size());
            m_bBindPoseReady=true;
        }
        m_vBindToAnimation.resize(m_vBindNames.size());
        for (unsigned i=0;i<m_vBindNames.size();++i)
            m_vBindToAnimation[i]=next->FindBoneByName(m_vBindNames[i].c_str());

        // Mesh indices refer to bind-skeleton order, not the current
        // animation's file order. Reject missing weighted bones.
        auto validate=[&](int bone) {
            if (bone!=-1 && (bone<0 || bone>=int(m_vBindToAnimation.size()) ||
                m_vBindToAnimation[bone]<0))
                RageException::Throw("Animation '%s' lacks referenced model bone %i",sAniName.c_str(),bone);
        };
        for (const msMesh& mesh : m_pGeometry->m_Meshes)
        {
            validate(mesh.nBoneIndex);
            for (const RageModelVertex& vertex : mesh.Vertices)
                validate(vertex.bone);
        }
        m_pCurAnimation=next;
    }
    // Restarting the same animation also evaluates frame zero immediately.
    SetBones(m_pCurAnimation,m_fCurFrame,m_vpBones);
    UpdateSkinMatrices();
    UpdateTempGeometry();
}

void Model::UpdateSkinMatrices()
{
    for (unsigned i=0;i<m_vBindToAnimation.size();++i)
    {
        const int animationBone=m_vBindToAnimation[i];
        if (animationBone<0)
            RageMatrixIdentity(&m_vSkinMatrices[i]); // unused bind bone
        else
            RageMatrixMultiply(&m_vSkinMatrices[i],&m_vpBones[animationBone].mFinal,&m_vBindInverse[i]);
    }
}

void Model::AdvanceFrame( float fDeltaTime )
{
	if( m_pGeometry == NULL || 
		m_pGeometry->m_Meshes.empty() || 
		!m_pCurAnimation )
	{
		return;	// bail early
	}

//	LOG->Trace( "m_fCurFrame = %f", m_fCurFrame );

    const double length=m_pCurAnimation->nTotalFrames;
    const double frame=double(m_fCurFrame)+FRAMES_PER_SECOND*double(fDeltaTime)*m_fCurAnimationRate;
    if (length>0 && std::isfinite(frame))
    {
        if (frame>=length && m_bRevertToDefaultAnimation && !m_sDefaultAnimation.empty() &&
            m_mapNameToAnimation.find(m_sDefaultAnimation)!=m_mapNameToAnimation.end())
        {
            PlayAnimation(m_sDefaultAnimation,m_fDefaultAnimationRate);
            return;
        }
        double remaining=std::fmod(std::fabs(frame),length);
        if (frame<0 && remaining>0) remaining=length-remaining;
        m_fCurFrame=remaining>=length?0:float(remaining);
    }
    else
        m_fCurFrame=0;
    SetBones(m_pCurAnimation,m_fCurFrame,m_vpBones);
    UpdateSkinMatrices();
    UpdateTempGeometry();
}

void Model::SetBones( const msAnimation* pAnimation, float fFrame, vector<myBone_t> &vpBones )
{
	for( int i : m_vBoneOrder )
	{
		const msBone *pBone = &pAnimation->Bones[i];
		int nPositionKeyCount = pBone->PositionKeys.size();
		int nRotationKeyCount = pBone->RotationKeys.size();
		if( nPositionKeyCount == 0 && nRotationKeyCount == 0 )
		{
            // A stationary child still follows its animated parent.
            vpBones[i].mRelativeFinal = vpBones[i].mRelative;
            const int parent = m_vBoneParents[i];
            if (parent == -1)
                vpBones[i].mFinal = vpBones[i].mRelativeFinal;
            else
                RageMatrixMultiply(&vpBones[i].mFinal,&vpBones[parent].mFinal,&vpBones[i].mRelativeFinal);
		}
		else
		{
			RageVector3 vPos;
			RageVector3 vRot;

			//
			// search for the adjacent position keys
			//
			const msPositionKey *pLastPositionKey = NULL, *pThisPositionKey = NULL;
			for( int j = 0; j < nPositionKeyCount; j++ )
			{
				const msPositionKey *pPositionKey = &pBone->PositionKeys[j];
				if( pPositionKey->fTime >= fFrame )
				{
					pThisPositionKey = pPositionKey;
					break;
				}
				pLastPositionKey = pPositionKey;
			}
			if( pLastPositionKey != NULL && pThisPositionKey != NULL )
			{
				float d = pThisPositionKey->fTime - pLastPositionKey->fTime;
				float s = (fFrame - pLastPositionKey->fTime) / d;
				vPos = pLastPositionKey->Position + (pThisPositionKey->Position - pLastPositionKey->Position) * s;
			}
			else if( pThisPositionKey != NULL )
				vPos = pThisPositionKey->Position;
			else if( pLastPositionKey != NULL )
				vPos = pLastPositionKey->Position;
            else
                vPos = RageVector3(0,0,0);

			//
			// search for the adjacent rotation keys
			//
			RageMatrix m;
			RageMatrixIdentity( &m );
			const msRotationKey *pLastRotationKey = NULL, *pThisRotationKey = NULL;
			for( int j = 0; j < nRotationKeyCount; j++ )
			{
				const msRotationKey *pRotationKey = &pBone->RotationKeys[j];
				if( pRotationKey->fTime >= fFrame )
				{
					pThisRotationKey = pRotationKey;
					break;
				}
				pLastRotationKey = pRotationKey;
			}
			if (pLastRotationKey != 0 && pThisRotationKey != 0)
			{
				const float s = SCALE( fFrame, pLastRotationKey->fTime, pThisRotationKey->fTime, 0, 1 );

				RageVector4 q1, q2, q;
				RageQuatFromHPR( &q1, pLastRotationKey->Rotation );
				RageQuatFromHPR( &q2, pThisRotationKey->Rotation );
				RageQuatSlerp( &q, q1, q2, s );

				RageMatrixFromQuat( &m, q );
			}
			else if (pThisRotationKey != NULL)
			{
				vRot = pThisRotationKey->Rotation;
				RageMatrixAngles( &m, vRot );
			}
			else if (pLastRotationKey != NULL)
			{
				vRot = pLastRotationKey->Rotation;
				RageMatrixAngles( &m, vRot );
			}
			m.m[3][0] = vPos[0];
			m.m[3][1] = vPos[1];
			m.m[3][2] = vPos[2];

			RageMatrixMultiply( &vpBones[i].mRelativeFinal, &vpBones[i].mRelative, &m );

			int nParentBone = m_vBoneParents[i];
			if( nParentBone == -1 )
				vpBones[i].mFinal = vpBones[i].mRelativeFinal;
			else
				RageMatrixMultiply( &vpBones[i].mFinal, &vpBones[nParentBone].mFinal, &vpBones[i].mRelativeFinal );
		}
	}
}

void Model::UpdateTempGeometry()
{
	if( m_pGeometry == NULL || m_pTempGeometry == NULL )
		return;

	for( unsigned i = 0; i < m_pGeometry->m_Meshes.size(); ++i )
	{
		const msMesh &origMesh = m_pGeometry->m_Meshes[i];
		msMesh &tempMesh = m_vTempMeshes[i];
		const vector<RageModelVertex> &origVertices = origMesh.Vertices;
		vector<RageModelVertex> &tempVertices = tempMesh.Vertices;
		for( unsigned j = 0; j < origVertices.size(); j++ )
		{
			RageVector3& tempPos =				tempVertices[j].p;
			RageVector3& tempNormal =			tempVertices[j].n;
			const RageVector3& originalPos =	origVertices[j].p;
			const RageVector3& originalNormal =	origVertices[j].n;
			int8_t bone =						origVertices[j].bone;

			if( bone == -1 )
			{
				tempNormal = originalNormal;
				tempPos = originalPos;
			}
			else
			{
				RageVec3TransformNormal( &tempNormal, &originalNormal, &m_vSkinMatrices[bone] );
				RageVec3TransformCoord( &tempPos, &originalPos, &m_vSkinMatrices[bone] );
			}
		}
	}

	// send the new vertices to the graphics card
	m_pTempGeometry->Change( m_vTempMeshes );
}

#ifdef __EMSCRIPTEN__
// Use the real Model/ModelManager path, not a separate skinning algorithm.
void Model::CheckBrowserSkinning(const CString& directory)
{
    Model first,second;
    first.Load(directory+"skin.txt");
    const vector<msMesh> source=first.m_pGeometry->m_Meshes;
    second.Load(directory+"skin.txt");
    auto close=[](const RageVector3& a,const RageVector3& b) {
        return fabsf(a.x-b.x)<0.001f && fabsf(a.y-b.y)<0.001f && fabsf(a.z-b.z)<0.001f;
    };
    auto immutable=[&]() {
        if (first.m_pGeometry!=second.m_pGeometry) return false;
        for (unsigned i=0;i<source.size();++i)
            for (unsigned j=0;j<source[i].Vertices.size();++j)
            {
                const RageModelVertex& v=first.m_pGeometry->m_Meshes[i].Vertices[j];
                if (!close(v.p,source[i].Vertices[j].p) || !close(v.n,source[i].Vertices[j].n))
                    return false;
            }
        return true;
    };
    auto pose=[&](const Model& model,float translation) {
        for (unsigned i=0;i<source.size();++i)
            for (unsigned j=0;j<source[i].Vertices.size();++j)
            {
                const RageModelVertex& original=source[i].Vertices[j];
                const int rigid=source[i].nBoneIndex;
                RageVector3 p,n;
                if (rigid!=-1)
                {
                    RageVec3TransformCoord(&p,&original.p,&model.m_vSkinMatrices[rigid]);
                    RageVec3TransformNormal(&n,&original.n,&model.m_vSkinMatrices[rigid]);
                }
                else
                {
                    p=model.m_vTempMeshes[i].Vertices[j].p;
                    n=model.m_vTempMeshes[i].Vertices[j].n;
                }
                if (!close(p,original.p+RageVector3(translation,0,0)) || !close(n,original.n))
                    return false;
            }
        return true;
    };
    const bool rest=source.size()==2 && source[0].nBoneIndex==-1 &&
        source[1].nBoneIndex==1 && close(source[0].Vertices[0].p,RageVector3(10,0,0)) &&
        pose(first,0) && pose(second,0);
    first.AdvanceFrame(1);
    const bool animated=pose(first,60) && pose(second,0);
    first.PlayAnimation(DEFAULT_ANIMATION_NAME);
    const bool restart=pose(first,0);
    first.AdvanceFrame(-0.5f);
    const bool reverse=pose(first,90);
    first.LoadMilkshapeAsciiBones("reordered",directory+"skin-reordered.txt");
    first.PlayAnimation("reordered");
    first.AdvanceFrame(1);
    const bool reordered=pose(first,100) && pose(second,0);
    first.PlayAnimation(DEFAULT_ANIMATION_NAME);
    const bool switched=pose(first,0) && immutable();
    LOG->Trace("Browser skinning checks: rest=%i animate=%i restart=%i reverse=%i reordered=%i immutable=%i",
        rest,animated,restart,reverse,reordered,switched);
}
#endif

void Model::Update( float fDelta )
{
	Actor::Update( fDelta );
	AdvanceFrame( fDelta );

	for( unsigned i = 0; i < m_Materials.size(); ++i )
	{
		m_Materials[i].diffuse.Update( fDelta );
		m_Materials[i].alpha.Update( fDelta );
	}
}

int Model::GetNumStates() const
{
	int iMaxStates = 0;
	FOREACH_CONST( msMaterial, m_Materials, m )
		iMaxStates = max( iMaxStates, m->diffuse.GetNumStates() );
	return iMaxStates;
}

void Model::SetState( int iNewState )
{
	FOREACH( msMaterial, m_Materials, m )
	{
		m->diffuse.SetState( iNewState );
		m->alpha.SetState( iNewState );
	}
}

float Model::GetAnimationLengthSeconds() const
{
	float fSeconds = 0;
	FOREACH_CONST( msMaterial, m_Materials, m )
		fSeconds = max( fSeconds, m->diffuse.GetAnimationLengthSeconds() );
	return fSeconds;
}

void Model::SetSecondsIntoAnimation( float fSeconds )
{
	FOREACH( msMaterial, m_Materials, m )
	{
		m->diffuse.SetSecondsIntoAnimation( fSeconds );
		m->alpha.SetSecondsIntoAnimation( fSeconds );
	}
}

/*
void Model::HandleCommand( const Command &command )
{
	BeginHandleArgs;

	const CString& sName = command.GetName();
	if( sName=="play" )
	{
		PlayAnimation( sArg(1),fArg(2) );
	}
	else
	{
		Actor::HandleCommand( command );
		return;
	}

	EndHandleArgs;
}
*/

bool Model::MaterialsNeedNormals() const
{
	FOREACH_CONST( msMaterial, m_Materials, m )
	{
		if( m->NeedsNormals() )
			return true;
	}
	return false;
}

/*
 * (c) 2003-2004 Chris Danford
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
