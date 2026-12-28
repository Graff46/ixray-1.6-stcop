//	CarPassengers.cpp
//	НПС-пассажиры для CCar.
//
//	Позиция НПС считается так же, как позиция ГГ: берётся трансформ места
//	(кости) внутри модели машины и умножается на XFORM машины.
//	Список мест задаётся в car_definition модели:
//		passenger_places	= seat_right, seat_back_left	; список костей
//		passenger_place		= seat_right					; одно место
//	Если ключи не заданы, место ищется автоматически как "напарник" кости
//	водителя (driver_place = seat_left -> seat_right).

#include "StdAfx.h"
#include "Car.h"
#include "holder_custom.h"
#include "Level.h"
#include "../Include/xrRender/Kinematics.h"
#include "ai/stalker/ai_stalker.h"
#include "Actor.h"
#include "../xrCore/EngineExternal.h"

namespace
{
	//	Меняет в имени кости "left" на "right" (и наоборот)
	bool	MakeMirrorBoneName(LPCSTR source, string64& result)
	{
		result[0] = 0;
		if (!source || !source[0])
			return false;

		xr_string	name = source;
		xr_string	from, to;

		if (xr_string::npos != name.find("left"))
		{
			from = "left";
			to = "right";
		}
		else if (xr_string::npos != name.find("right"))
		{
			from = "right";
			to = "left";
		}
		else
			return false;

		name.replace(name.find(from), from.size(), to);
		xr_strcpy(result, sizeof(string64), name.c_str());
		return true;
	}

	//	Направление "от машины наружу" (по горизонтали): от центра машины
	//	к точке. Если точка совпала с центром - берём fallback.
	Fvector OutwardDirection(const Fvector& center, const Fvector& point, const Fvector& fallback)
	{
		Fvector result;
		result.sub(point, center);
		result.y = 0.f;

		if (result.square_magnitude() <= EPS_L)
			result.set(fallback);
		else
			result.normalize_safe();

		return result;
	}
};

void CCar::ResetPassengerSeats()
{
	m_passenger_seats.clear();
	m_passenger_seats_inited = false;
}

bool CCar::AddPassengerSeat(LPCSTR bone_name)
{
	if (!bone_name || !bone_name[0])
		return false;

	IKinematics* K = smart_cast<IKinematics*>(Visual());
	if (!K)
		return false;

	u16 const bone_id = K->LL_BoneID(bone_name);
	if (bone_id == BI_NONE)
		return false;

	for (SPassengerSeat const& seat : m_passenger_seats)
	{
		if (seat.bone_name.size() && 0 == _stricmp(*seat.bone_name, bone_name))
			return false;
	}

	//	Используем bind-трансформ кости: он не зависит от текущей позы
	//	машины (двери/колёса/подвеска), в отличие от живого mTransform.
	xr_vector<Fmatrix> bind_transforms;
	K->LL_GetBindTransform(bind_transforms);
	if (u32(bone_id) >= u32(bind_transforms.size()))
		return false;

	SPassengerSeat seat;
	seat.bone_name	= bone_name;
	seat.xform		= bind_transforms[bone_id];
	m_passenger_seats.push_back(seat);
	return true;
}

void CCar::InitPassengerSeats()
{
	if (m_passenger_seats_inited)
		return;

	m_passenger_seats_inited = true;
	m_passenger_seats.clear();

	IKinematics* K = smart_cast<IKinematics*>(Visual());
	if (!K)
		return;

	CInifile* ini = K->LL_UserData();
	if (!ini || !ini->section_exist("car_definition"))
		return;

	//	1. Явно заданные места пассажиров
	if (ini->line_exist("car_definition", "passenger_places"))
	{
		LPCSTR		list = ini->r_string("car_definition", "passenger_places");
		int const	count = _GetItemCount(list);
		string64	buffer;

		for (int i = 0; i < count; ++i)
		{
			_GetItem(list, i, buffer);
			AddPassengerSeat(buffer);
		}
	}

	if (ini->line_exist("car_definition", "passenger_place"))
		AddPassengerSeat(ini->r_string("car_definition", "passenger_place"));

	if (!m_passenger_seats.empty())
	{
		Msg("* [%s]: passenger seats: %u (defined in car_definition)", cName().c_str(), u32(m_passenger_seats.size()));
		return;
	}

	//	2. Автоматически: ищем кость-"напарник" для места водителя
	if (ini->line_exist("car_definition", "driver_place"))
	{
		shared_str const driver_bone = ini->r_string("car_definition", "driver_place");
		string64		 mirror_name;
		if (MakeMirrorBoneName(*driver_bone, mirror_name) && AddPassengerSeat(mirror_name))
		{
			Msg("* [%s]: passenger seats: 1 (auto, bone %s)", cName().c_str(), mirror_name);
			return;
		}
	}

	//	3. Костей мест в модели нет - строим место из трансформа водителя,
	//	   отражённого по поперечной оси машины (X). Так пассажирское место
	//	   есть у любой машины, даже если в её модели нет отдельной кости.
	Fmatrix driver_xform;
	if (!GetDriverSeatTransform(driver_xform))
		return;

	driver_xform.c.x = -driver_xform.c.x;
	if (_abs(driver_xform.c.x) < 0.1f)	//	место водителя по центру
		driver_xform.c.x = 0.45f;

	SPassengerSeat seat;
	seat.xform = driver_xform;
	m_passenger_seats.push_back(seat);

	Msg("* [%s]: passenger seats: 1 (auto, mirrored driver transform)", cName().c_str());
}

bool CCar::GetDriverSeatTransform(Fmatrix& result)
{
	IKinematics* K = smart_cast<IKinematics*>(Visual());
	if (!K)
		return false;

	CInifile* ini = K->LL_UserData();
	if (!ini || !ini->section_exist("car_definition"))
		return false;

	if (ini->line_exist("car_definition", "driver_position") &&
		ini->line_exist("car_definition", "driver_direction"))
	{
		Fvector direction = ini->r_fvector3("car_definition", "driver_direction");
		if (direction.square_magnitude() < EPS_L)
			return false;

		direction.normalize();

		Fvector up;
		up.set(0.f, 1.f, 0.f);

		result.identity();
		result.k.set(direction);
		result.i.crossproduct(up, direction);
		result.i.normalize_safe();
		result.j.crossproduct(direction, result.i);
		result.j.normalize_safe();
		result.c.set(ini->r_fvector3("car_definition", "driver_position"));
		return true;
	}

	u16 bone_id = BI_NONE;
	if (ini->line_exist("car_definition", "driver_place"))
		bone_id = K->LL_BoneID(ini->r_string("car_definition", "driver_place"));

	if (bone_id == BI_NONE)
		bone_id = K->LL_GetBoneRoot();

	xr_vector<Fmatrix> bind_transforms;
	K->LL_GetBindTransform(bind_transforms);
	if (u32(bone_id) >= u32(bind_transforms.size()))
		return false;

	result.set(bind_transforms[bone_id]);
	return true;
}

u16 CCar::PassengerSeatsCount()
{
	InitPassengerSeats();
	return u16(m_passenger_seats.size());
}

bool CCar::PassengerSeatOccupied(u16 seat)
{
	InitPassengerSeats();
	if (u32(seat) >= u32(m_passenger_seats.size()))
		return false;

	return (m_passenger_seats[seat].occupant != nullptr);
}

CGameObject* CCar::Passenger(u16 seat)
{
	InitPassengerSeats();
	if (u32(seat) >= u32(m_passenger_seats.size()))
		return nullptr;

	return m_passenger_seats[seat].occupant;
}

u16 CCar::PassengerSeatOf(CGameObject* npc)
{
	if (!npc)
		return u16(-1);

	InitPassengerSeats();
	for (u16 i = 0; i < (u16)m_passenger_seats.size(); ++i)
	{
		if (m_passenger_seats[i].occupant == npc)
			return i;
	}

	return u16(-1);
}

u16 CCar::FirstFreePassengerSeat()
{
	InitPassengerSeats();
	for (u16 i = 0; i < (u16)m_passenger_seats.size(); ++i)
	{
		if (!m_passenger_seats[i].occupant)
			return i;
	}

	return u16(-1);
}

bool CCar::CanAttachPassenger(u16 seat)
{
	if (b_exploded || CPHDestroyable::Destroyed())
		return false;

	InitPassengerSeats();
	if (u32(seat) >= u32(m_passenger_seats.size()))
		return false;

	return (m_passenger_seats[seat].occupant == nullptr);
}

bool CCar::AttachPassenger(CGameObject* npc, u16 seat)
{
	if (!npc || !CanAttachPassenger(seat))
		return false;

	m_passenger_seats[seat].occupant = npc;
	return true;
}

void CCar::DetachPassenger(CGameObject* npc)
{
	u16 const seat = PassengerSeatOf(npc);
	if (seat == u16(-1))
		return;

	m_passenger_seats[seat].occupant = nullptr;
}

void CCar::DetachAllPassengers()
{
	if (!m_passenger_seats_inited)
		return;

	for (u16 i = 0; i < (u16)m_passenger_seats.size(); ++i)
	{
		CGameObject* npc = m_passenger_seats[i].occupant;
		if (!npc)
			continue;

		//	Сначала освобождаем место, чтобы detach_Vehicle не рекурсировал
		m_passenger_seats[i].occupant = nullptr;

		if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(npc))
			stalker->detach_Vehicle();
	}
}

void CCar::ReleaseAllPassengers()
{
	if (!m_passenger_seats_inited)
		return;

	for (SPassengerSeat& seat : m_passenger_seats)
	{
		CGameObject* npc = seat.occupant;
		seat.occupant = nullptr;

		if (!npc)
			continue;

		if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(npc))
			stalker->release_Vehicle();
	}
}

Fmatrix CCar::PassengerSeatTransform(u16 seat)
{
	InitPassengerSeats();
	if (u32(seat) >= u32(m_passenger_seats.size()))
	{
		Fmatrix result;
		result.identity();
		return result;
	}

	return m_passenger_seats[seat].xform;
}

Fvector CCar::PassengerExitPosition(u16 seat)
{
	InitPassengerSeats();

	Fvector				result = Position();
	if (u32(seat) >= u32(m_passenger_seats.size()))
		return result;

	//	Мировая позиция места пассажира
	Fmatrix seat_xform;
	seat_xform.mul_43(XFORM(), m_passenger_seats[seat].xform);

	//	Ищем ближайшую дверь машины – её точка выхода рассчитана для ГГ
	//	и гарантированно находится вне корпуса.
	float	best_distance = flt_max;
	bool	found = false;

	for (xr_map<u16, CCarDoor>::iterator i = m_doors.begin(); i != m_doors.end(); ++i)
	{
		Fvector exit_position;
		i->second.GetExitPosition(exit_position);

		float const distance = exit_position.distance_to(seat_xform.c);
		if (distance < best_distance)
		{
			best_distance = distance;
			result = exit_position;
			found = true;
		}
	}

	if (found)
		return result;

	//	Дверей нет – отходим в сторону от центра машины
	result.set(seat_xform.c);
	result.mad(OutwardDirection(XFORM().c, seat_xform.c, XFORM().i), 1.0f);
	return result;
}

Fvector CCar::PassengerExitDirection(u16 seat)
{
	InitPassengerSeats();

	Fmatrix seat_xform;
	if (seat < m_passenger_seats.size())
		seat_xform.mul_43(XFORM(), m_passenger_seats[seat].xform);
	else
		seat_xform.set(XFORM());

	return OutwardDirection(XFORM().c, seat_xform.c, XFORM().i);
}

void CCar::UpdatePassengers()
{
	if (!m_passenger_seats_inited)
		return;

	for (SPassengerSeat& seat : m_passenger_seats)
	{
		if (!seat.occupant)
			continue;

		if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(seat.occupant))
			stalker->update_VehicleTransform();
	}
}

bool CCar::BoardNearbyStalkers()
{
	if (b_exploded || CPHDestroyable::Destroyed())
		return false;

	if (EngineExternal()[EEngineExternalGame::EnableNPCCarPassengers] == false)
		return false;

	//	В сетевой игре пассажиры не синхронизируются
	if (!IsGameTypeSingle())
		return false;

	if (FirstFreePassengerSeat() == u16(-1))
		return false;

	//	Радиус, в котором пешие НПС считаются "рядом с машиной"
	float const		board_distance	= 8.f;
	CEntityAlive* const	actor			= Actor();
	bool				boarded			= false;

	for (u32 i = 0; i < Level().Objects.o_count(); ++i)
	{
		CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(Level().Objects.o_get_by_iterator(i));
		if (!stalker)
			continue;

		if (stalker->getDestroy() || !stalker->g_Alive() || stalker->wounded())
			continue;

		if (stalker->in_Vehicle())
			continue;

		if (stalker->Position().distance_to(Position()) > board_distance)
			continue;

		//	в машину садятся только "свои"
		if (actor && stalker->is_relation_enemy(actor))
			continue;

		if (!stalker->attach_Vehicle(this))
			continue;

		boarded = true;

		if (FirstFreePassengerSeat() == u16(-1))
			break;
	}

	return boarded;
}
