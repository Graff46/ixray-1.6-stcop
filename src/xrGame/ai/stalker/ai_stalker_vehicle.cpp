//	ai_stalker_vehicle.cpp
//	НПС-пассажир транспорта (CCar).
//
//	Посадка (attach_Vehicle):
//		- занимает свободное место пассажира в машине;
//		- отключает ИИ-передвижение (movement().enable_movement(false));
//		- уничтожает физический character (НПС перестаёт сталкиваться с миром);
//		- отключает анимации (анимации не обновляются, костные колбэки снимаются);
//		- ставит НПС на место пассажира так же, как ГГ: XFORM_машины * трансформ места.
//
//	Высадка (detach_Vehicle):
//		- возвращает физический character и ставит НПС в точку выхода;
//		- восстанавливает ориентацию, анимации и ИИ-передвижение, чтобы НПС
//		  снова полноценно работал в игровом мире.

#include "stdafx.h"

#include <math.h>

#include "ai_stalker.h"
#include "ai_stalker_impl.h"

#include "../../Car.h"
#include "../../holder_custom.h"
#include "../../CharacterPhysicsSupport.h"
#include "../../PHMovementControl.h"
#include "../../movement_manager.h"
#include "../../stalker_movement_manager_smart_cover.h"
#include "../../stalker_animation_manager.h"
#include "../../Inventory.h"
#include "../../Level.h"

#include "../../../Include/xrRender/Kinematics.h"
#include "../../../Include/xrRender/KinematicsAnimated.h"

bool CAI_Stalker::attach_Vehicle(CCar* car, u16 seat)
{
	if (!car)
		return false;

	if (m_vehicle)
		return false;		//	НПС уже находится в машине

	if (!g_Alive())
		return false;

	if (seat == u16(-1))
		seat = car->FirstFreePassengerSeat();

	if (!car->CanAttachPassenger(seat))
		return false;

	if (!car->AttachPassenger(this, seat))
		return false;

	m_vehicle		= car;
	m_vehicle_seat	= seat;
	m_vehicle_xform.identity();

	//	1. Если НПС двигался анимационным контроллером - корректно завершаем
	//	   его (destroy_anim_mov_ctrl сам восстановит флаг movement).
	if (animation_movement_controlled())
		destroy_anim_mov_ctrl();

	//	2. Отключаем ИИ-передвижение. Позиция "до посадки" запоминается
	//	   менеджером, поэтому при высадке путь будет перестроен.
	movement().enable_movement		(false);
	movement().set_desirable_speed	(0.f);
	movement().clear_path			();

	//	3. Убираем физический character: пока НПС сидит в машине,
	//	   он не должен ни с чем сталкиваться и "выдавливаться" из салона.
	CCharacterPhysicsSupport* support = character_physics_support();
	CPHMovementControl* movement_control = support ? support->movement() : nullptr;
	if (movement_control && movement_control->CharacterExist())
		movement_control->DestroyCharacter();

	//	Сбрасываем "висящий" урон от столкновений: пока НПС сидит в машине,
	//	он не должен получать урон от старого контакта (см. apply_collision_hit).
	if (movement_control)
		movement_control->gcontact_HealthLost = 0.f;

	//	4. Отключаем анимации: костные колбэки (повороты головы/торса) и
	//	   обновление анимаций в UpdateCL (см. SelectAnimation/UpdateCL).
	animation().remove_bone_callbacks();

	//	Не даём анимации стартовать заново: обнуляем накопленные состояния.
	animation().clear_script_animations();

	//	5. Ставим НПС на место пассажира
	update_VehicleTransform();
	spatial_move();

	Msg("* [%s]: boarded vehicle [%s], seat %u", cName().c_str(), car->cName().c_str(), u32(seat));
	return true;
}

void CAI_Stalker::release_Vehicle()
{
	if (!m_vehicle)
		return;

	CCar* const car = m_vehicle;

	m_vehicle		= nullptr;
	m_vehicle_seat	= u16(-1);
	m_vehicle_xform.identity();

	car->DetachPassenger(this);
}

void CAI_Stalker::detach_Vehicle()
{
	if (!m_vehicle)
		return;

	CCar* const	car = m_vehicle;
	u16 const	seat = m_vehicle_seat;

	//	Точка и направление выхода считаются до снятия регистрации на машине
	Fvector const exit_position	= car->PassengerExitPosition(seat);
	Fvector const exit_direction = car->PassengerExitDirection(seat);

	car->DetachPassenger(this);

	m_vehicle		= nullptr;
	m_vehicle_seat	= u16(-1);
	m_vehicle_xform.identity();

	CCharacterPhysicsSupport* support = character_physics_support();
	CPHMovementControl* movement_control = support ? support->movement() : nullptr;

	//	1. Возвращаем НПС в игровой мир: физический character.
	//	Сначала переносим внутреннюю позицию в точку выхода - бокс персонажа
	//	создаётся именно там (а не в точке, где НПС садился в машину).
	if (movement_control)
		movement_control->SetPosition(exit_position);

	if (movement_control && !movement_control->CharacterExist())
	{
		if (!movement_control->ActivateBoxDynamic(0))
		{
			//	Страховка: бокс не активировался (например, из-за препятствия
			//	в точке выхода) - создаём character принудительно, чтобы НПС
			//	не остался без физики.
			movement_control->CreateCharacter();
			movement_control->EnableCharacter();
		}
	}

	//	2. Ориентация: разворачиваем НПС по направлению выхода
	Fvector direction;
	direction.set(exit_direction);
	direction.y = 0.f;
	direction.normalize_safe();

	float const yaw = (direction.square_magnitude() > EPS_L) ? atan2f(direction.x, direction.z) : NET_Last.o_model;

	XFORM().rotateY(yaw);
	XFORM().c.set(exit_position);

	NET_Last.p_pos.set(exit_position);
	NET_Last.o_model = yaw;
	NET_Last.o_torso.yaw = yaw;
	NET_Last.o_torso.pitch = 0.f;

	movement().m_body.current.yaw = yaw;
	movement().m_body.target.yaw = yaw;
	movement().m_body.current.pitch = 0.f;
	movement().m_body.target.pitch = 0.f;

	movement().m_head.current.yaw = yaw;
	movement().m_head.target.yaw = yaw;
	movement().m_head.current.pitch = 0.f;
	movement().m_head.target.pitch = 0.f;

	//	3. Ставим физический character в точку выхода
	if (movement_control && movement_control->CharacterExist())
	{
		movement_control->SetPosition	(exit_position);
		movement_control->SetVelocity	(Fvector().set(0.f, 0.f, 0.f));
		movement_control->EnableCharacter();
	}

	//	4. Возвращаем ИИ-передвижение и анимации
	movement().enable_movement		(true);
	movement().set_desirable_speed	(0.f);
	movement().clear_path			();

	animation().reinit();
	animation().assign_bone_callbacks();

	//	5. Обновляем позицию в игровом мире (spatial + AI-location)
	spatial_move();

	Msg("* [%s]: left vehicle [%s]", cName().c_str(), car->cName().c_str());
}

void CAI_Stalker::update_VehicleTransform()
{
	if (!m_vehicle)
		return;

	m_vehicle_xform.mul_43(m_vehicle->XFORM(), m_vehicle->PassengerSeatTransform(m_vehicle_seat));
	apply_VehicleTransform();
}

void CAI_Stalker::apply_VehicleTransform()
{
	if (!m_vehicle)
		return;

	XFORM().set(m_vehicle_xform);

	Fvector direction;
	direction.set(m_vehicle_xform.k);
	direction.y = 0.f;
	direction.normalize_safe();

	float const yaw = (direction.square_magnitude() > EPS_L) ? atan2f(direction.x, direction.z) : NET_Last.o_model;

	//	Синхронизируем "сетевые"/АИ-ориентации, чтобы базовый UpdateCL и
	//	повороты головы не пытались развернуть НПС относительно машины.
	NET_Last.p_pos.set(m_vehicle_xform.c);
	NET_Last.o_model = yaw;
	NET_Last.o_torso.yaw = yaw;
	NET_Last.o_torso.pitch = 0.f;

	movement().m_body.current.yaw = yaw;
	movement().m_body.target.yaw = yaw;
	movement().m_body.current.pitch = 0.f;
	movement().m_body.target.pitch = 0.f;

	movement().m_head.current.yaw = yaw;
	movement().m_head.target.yaw = yaw;
	movement().m_head.current.pitch = 0.f;
	movement().m_head.target.pitch = 0.f;
}
