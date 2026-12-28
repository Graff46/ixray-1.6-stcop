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
#include "../../Actor.h"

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

	//	6. Поза "сидит за рулём". НПС не играет свои анимации (см. SelectAnimation),
	//	поэтому модель оставалась стоять, а анимация ходьбы продолжала
	//	прокручиваться и ноги "дёргались". Копируем позу с ГГ - он в машине
	//	сидит в steering_*_idle - и жёстко фиксируем её на костях НПС.
	vehicle_pose_apply();

	Msg("* [%s]: boarded vehicle [%s], seat %u", cName().c_str(), car->cName().c_str(), u32(seat));
	return true;
}

void CAI_Stalker::release_Vehicle()
{
	if (!m_vehicle)
		return;

	CCar* const car = m_vehicle;

	//	Снимаем позу сидя: кости снова должны считаться из анимаций.
	vehicle_pose_release();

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

	//	Позу сидя снимаем до reinit/assign_bone_callbacks, иначе наш callback
	//	(с overwrite) переживёт возврат НПС в мир и модель останется сидеть.
	vehicle_pose_release();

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

	//	Поза сидя копируется с ГГ каждый кадр - НПС "дышит" и повторяет
	//	движения рук на руле вместе с ним.
	vehicle_pose_refresh();
}


//////////////////////////////////////////////////////////////////////////
//	Поза "сидит за рулём"
//////////////////////////////////////////////////////////////////////////
//	ГГ, сидя в машине, играет на двух партициях steering_torso_idle и
//	steering_legs_idle (см. CActor::attach_Vehicle в ActorVehicle.cpp).
//	Эти движения есть только в анимационном наборе модели ГГ
//	(actors\stalker_hero\stalker_hero_1.ogf), у моделей НПС их нет, поэтому
//	просто проиграть их НПС нельзя.
//
//	Поэтому поза не проигрывается, а КОПИРУЕТСЯ: скелет у всех моделей
//	сталкеров один и тот же (bip01_*), и матрицы костей в пространстве
//	модели совпадают. Мы читаем позу ГГ и записываем её в кости НПС через
//	callback с флагом overwrite - анимация НПС (стойка, шаги) на эти кости
//	вообще не влияет, поэтому ноги не "дёргаются" при движении машины.

namespace vehicle_pose
{
	//	Параметр callback'а - матрица кости в пространстве модели.
	void _BCL bone_callback(CBoneInstance* bone)
	{
		Fmatrix* const target = static_cast<Fmatrix*>(bone->callback_param());
		if (!target)
			return;

		bone->mTransform.set(*target);
	}

	//	Источник позы - ГГ, сидящий в транспорте. Если ГГ не в машине,
	//	копировать нечего.
	IKinematics* source()
	{
		CActor* const actor = Actor();
		if (!actor || !actor->g_Alive() || !actor->Holder())
			return nullptr;

		return actor->Visual() ? actor->Visual()->dcast_PKinematics() : nullptr;
	}

	//	Резервный вариант (ГГ не в транспорте): пробуем проиграть те же
	//	движения, что играет ГГ. Если в наборе анимаций модели НПС их нет,
	//	ID_Cycle_Safe вернёт пустой MotionID и ничего не произойдёт.
	void fallback_cycle(IKinematicsAnimated* kinematics, LPCSTR name)
	{
		if (!kinematics || !name)
			return;

		MotionID const motion = kinematics->ID_Cycle_Safe(name);
		if (!motion)
			return;

		kinematics->PlayCycle(motion);
	}
}

void CAI_Stalker::vehicle_pose_apply()
{
	vehicle_pose_release();

	//	ГГ переключается на steering_*_idle в CActor::attach_Vehicle уже ПОСЛЕ
	//	посадки НПС (машина сначала сажает ГГ, потом пассажиров), а кости
	//	считаются в следующем кадре. Поэтому позу снимаем с задержкой.
	m_vehicle_pose_pending	= true;
	m_vehicle_pose_time		= Device.dwTimeGlobal + 200;

	//	Если ГГ ещё не в машине, снимать позу не с кого: проигрываем
	//	steering_* из набора НПС (если они там есть), а копирование позы
	//	оставляем в ожидании - если ГГ сядет позже, поза будет снята с него.
	if (!vehicle_pose::source())
		vehicle_pose_fallback();
}

void CAI_Stalker::vehicle_pose_refresh()
{
	if (m_vehicle_pose_pending)
	{
		if (Device.dwTimeGlobal < m_vehicle_pose_time)
			return;

		if (!vehicle_pose_capture())
		{
			//	ГГ всё ещё не в машине - попробуем позже.
			m_vehicle_pose_time = Device.dwTimeGlobal + 500;
			return;
		}

		m_vehicle_pose_pending = false;
		return;
	}

	if (m_vehicle_pose_ids.empty())
		return;

	IKinematics* const source = vehicle_pose::source();
	if (!source)
		return;

	u16 const source_count = source->LL_BoneCount();

	for (u32 i = 0, n = (u32)m_vehicle_pose_ids.size(); i < n; ++i)
	{
		u16 const bone_id	= m_vehicle_pose_ids[i];
		u16 const source_id	= m_vehicle_pose_source_ids[i];

		if (source_id >= source_count || bone_id >= (u16)m_vehicle_pose_bones.size())
			continue;

		m_vehicle_pose_bones[bone_id].set(source->LL_GetBoneInstance(source_id).mTransform);
	}
}

bool CAI_Stalker::vehicle_pose_capture()
{
	IKinematics* const destination = Visual() ? Visual()->dcast_PKinematics() : nullptr;
	if (!destination)
		return false;

	IKinematics* const source = vehicle_pose::source();
	if (!source)
		return false;

	//	Гарантируем свежую позу ГГ: поза снимается один раз (при посадке),
	//	а кости модели ГГ считаются в кадре рендера - без этого можно было бы
	//	зафиксировать на НПС устаревшую (стоячую) позу.
	source->CalculateBones(TRUE);

	u16 const bone_count = destination->LL_BoneCount();
	if (!bone_count)
		return false;

	IKinematics::accel* const bones = destination->LL_Bones();
	if (!bones)
		return false;

	//	Массив позы фиксируем по размеру ДО назначения callback'ов:
	//	перевыделение памяти сделало бы невалидными callback_param.
	m_vehicle_pose_bones.clear();
	m_vehicle_pose_bones.resize(bone_count, Fidentity);
	m_vehicle_pose_ids.clear();
	m_vehicle_pose_ids.reserve(bone_count);
	m_vehicle_pose_source_ids.clear();
	m_vehicle_pose_source_ids.reserve(bone_count);

	IKinematics::accel::const_iterator I = bones->begin();
	IKinematics::accel::const_iterator const E = bones->end();
	for (; I != E; ++I)
	{
		shared_str const&	name	= I->first;
		u16 const			bone_id	= I->second;

		if (bone_id >= bone_count)
			continue;

		u16 const source_id = source->LL_BoneID(name);
		if (source_id == BI_NONE)
			continue;

		m_vehicle_pose_bones[bone_id].set(source->LL_GetBoneInstance(source_id).mTransform);
		destination->LL_GetBoneInstance(bone_id).set_callback(bctCustom, &vehicle_pose::bone_callback, &m_vehicle_pose_bones[bone_id], TRUE);

		m_vehicle_pose_ids.push_back(bone_id);
		m_vehicle_pose_source_ids.push_back(source_id);
	}

	if (m_vehicle_pose_ids.empty())
	{
		m_vehicle_pose_bones.clear();
		return false;
	}

	destination->CalculateBones_Invalidate();
	return true;
}

void CAI_Stalker::vehicle_pose_release()
{
	m_vehicle_pose_pending = false;
	m_vehicle_pose_time = 0;

	if (m_vehicle_pose_ids.empty())
	{
		m_vehicle_pose_bones.clear();
		m_vehicle_pose_source_ids.clear();
		return;
	}

	IKinematics* const kinematics = Visual() ? Visual()->dcast_PKinematics() : nullptr;
	if (kinematics)
	{
		for (u32 i = 0, n = (u32)m_vehicle_pose_ids.size(); i < n; ++i)
			kinematics->LL_GetBoneInstance(m_vehicle_pose_ids[i]).reset_callback();

		kinematics->CalculateBones_Invalidate();
	}

	m_vehicle_pose_ids.clear();
	m_vehicle_pose_source_ids.clear();
	m_vehicle_pose_bones.clear();
}

void CAI_Stalker::vehicle_pose_fallback()
{
	IKinematicsAnimated* const kinematics = Visual() ? Visual()->dcast_PKinematicsAnimated() : nullptr;
	if (!kinematics)
		return;

	vehicle_pose::fallback_cycle(kinematics, "steering_legs_idle");
	vehicle_pose::fallback_cycle(kinematics, "steering_torso_idle");
}
