//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author:  James Stanard 
//

#pragma once

#include "GameCore.h"
#include "VectorMath.h"
#include "../Core/Math/BoundingSphere.h"

namespace Math
{
    class Camera;
}

using namespace Math;

class CameraController
{
public:
    // Assumes worldUp is not the X basis vector
    CameraController( Camera& camera ) : m_TargetCamera(camera) {}
    virtual ~CameraController() {}

    // Applies user input to the target camera without advancing per-frame camera matrices.
    virtual void ApplyInput( float dt ) = 0;

    // Convenience entry point for hosts that delegate per-frame Camera::Update() to the controller.
    void Update( float dt );

    // Helper function
    static void ApplyMomentum( float& oldValue, float& newValue, float deltaTime );

protected:
    Camera& m_TargetCamera;

private:
    CameraController& operator=( const CameraController& ) {return *this;}
};

// Free-fly controller that treats the target Camera as the single source of truth for pose
// and applies input deltas on top of whatever pose Camera currently holds.
class FlyingFPSCamera : public CameraController
{
public:
    FlyingFPSCamera( Camera& camera, Vector3 worldUp );

    virtual void ApplyInput( float dt ) override;

    void SlowMovement( bool enable ) { m_FineMovement = enable; }
    void SlowRotation( bool enable ) { m_FineRotation = enable; }

    void EnableMomentum( bool enable ) { m_Momentum = enable; }

    void SetMoveSpeed( float speed ) { m_MoveSpeed = m_StrafeSpeed = speed; }

    // Sets camera orientation and position directly without calling Camera::Update().
    void SetHeadingPitchAndPosition(float heading, float pitch, const Vector3& position);

private:

    Vector3 m_WorldUp;
    float m_HorizontalLookSensitivity;
    float m_VerticalLookSensitivity;
    float m_MoveSpeed;
    float m_StrafeSpeed;
    float m_MouseSensitivityX;
    float m_MouseSensitivityY;

    bool m_FineMovement;
    bool m_FineRotation;
    bool m_Momentum;

    float m_LastYaw;
    float m_LastPitch;
    float m_LastForward;
    float m_LastStrafe;
    float m_LastAscent;
};

// Orbit controller that maintains its own spherical orbit state around a focus sphere
// and writes the derived transform to Camera each frame (not compatible with external pose writes).
class OrbitCamera : public CameraController
{
public:
    OrbitCamera( Math::Camera& camera, 
        Math::BoundingSphere focus,
        Math::Vector3 upVec = Math::Vector3(Math::kYUnitVector) );

    virtual void ApplyInput( float dt ) override;

    void EnableMomentum( bool enable ) { m_Momentum = enable; }

private:
    OrbitCamera& operator=( const OrbitCamera& ) {return *this;}

    Math::BoundingSphere m_ModelBounds;
    Math::Vector3 m_WorldUp;

    float m_JoystickSensitivityX;
    float m_JoystickSensitivityY;

    float m_MouseSensitivityX;
    float m_MouseSensitivityY;

    float m_CurrentHeading;
    float m_CurrentPitch;
    float m_CurrentCloseness;

    bool m_Momentum;

    float m_LastYaw;
    float m_LastPitch;
    float m_LastForward;
};
