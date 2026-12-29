//	CarPassengers.cpp
//	НПС-пассажиры для CCar - см. CarPassengers.h.

#include "StdAfx.h"
#include "CarPassengers.h"

#include "Car.h"
#include "CarDoors.h"
#include "holder_custom.h"
#include "Level.h"
#include "Actor.h"
#include "../xrCore/EngineExternal.h"
#include "../Include/xrRender/Kinematics.h"
#include "ai/stalker/ai_stalker.h"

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

void CCarPassengers::Reset()
{
	m_seats.clear();
	m_inited = false;
}

void CCarPassengers::Init()
{
	if (m_inited || !m_car)
		return;

	m_inited = true;
	m_seats.clear();

	IKinematics* K = m_car->Visual() ? m_car->Visual()->dcast_PKinematics() : nullptr;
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
			AddSeat(buffer);
		}
	}

	if (ini->line_exist("car_definition", "passenger_place"))
		AddSeat(ini->r_string("car_definition", "passenger_place"));

	if (!m_seats.empty())
	{
		Msg("* [%s]: passenger seats: %u (defined in car_definition)", m_car->cName().c_str(), u32(m_seats.size()));
		return;
	}

	//	2. Автоматически: ищем кость-"напарник" для места водителя
	if (ini->line_exist("car_definition", "driver_place"))
	{
		shared_str const driver_bone = ini->r_string("car_definition", "driver_place");
		string64		 mirror_name;
		if (MakeMirrorBoneName(*driver_bone, mirror_name) && AddSeat(mirror_name))
		{
			Msg("* [%s]: passenger seats: 1 (auto, bone %s)", m_car->cName().c_str(), mirror_name);
			return;
		}
	}

	//	3. Костей мест в модели нет - строим место из трансформа водителя,
	//	   отражённого по поперечной оси машины (X). Так пассажирское место
	//	   есть у любой машины, даже если в её модели нет отдельной кости.
	Fmatrix driver_xform;
	if (!DriverSeatTransform(driver_xform))
		return;

	driver_xform.c.x = -driver_xform.c.x;
	if (_abs(driver_xform.c.x) < 0.1f)	//	место водителя по центру
		driver_xform.c.x = 0.45f;

	SSeat seat;
	seat.xform = driver_xform;
	m_seats.push_back(seat);

	Msg("* [%s]: passenger seats: 1 (auto, mirrored driver transform)", m_car->cName().c_str());
}

bool CCarPassengers::AddSeat(LPCSTR bone_name)
{
	if (!m_car || !bone_name || !bone_name[0])
		return false;

	IKinematics* K = m_car->Visual() ? m_car->Visual()->dcast_PKinematics() : nullptr;
	if (!K)
		return false;

	u16 const bone_id = K->LL_BoneID(bone_name);
	if (bone_id == BI_NONE)
		return false;

	for (SSeat const& seat : m_seats)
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

	SSeat seat;
	seat.bone_name	= bone_name;
	seat.xform		= bind_transforms[bone_id];
	m_seats.push_back(seat);
	return true;
}

bool CCarPassengers::DriverSeatTransform(Fmatrix& result)
{
	if (!m_car)
		return false;

	IKinematics* K = m_car->Visual() ? m_car->Visual()->dcast_PKinematics() : nullptr;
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

u16 CCarPassengers::Count()
{
	Init();
	return u16(m_seats.size());
}

bool CCarPassengers::Occupied(u16 seat)
{
	Init();
	if (u32(seat) >= u32(m_seats.size()))
		return false;

	return (m_seats[seat].occupant != nullptr);
}

CGameObject* CCarPassengers::Passenger(u16 seat)
{
	Init();
	if (u32(seat) >= u32(m_seats.size()))
		return nullptr;

	return m_seats[seat].occupant;
}

u16 CCarPassengers::SeatOf(CGameObject* npc)
{
	if (!npc)
		return u16(-1);

	Init();
	for (u16 i = 0; i < (u16)m_seats.size(); ++i)
	{
		if (m_seats[i].occupant == npc)
			return i;
	}

	return u16(-1);
}

u16 CCarPassengers::FirstFree()
{
	Init();
	for (u16 i = 0; i < (u16)m_seats.size(); ++i)
	{
		if (!m_seats[i].occupant)
			return i;
	}

	return u16(-1);
}

bool CCarPassengers::CanAttach(u16 seat)
{
	if (!m_car || m_car->b_exploded || m_car->Destroyed())
		return false;

	Init();
	if (u32(seat) >= u32(m_seats.size()))
		return false;

	return (m_seats[seat].occupant == nullptr);
}

bool CCarPassengers::Attach(CGameObject* npc, u16 seat)
{
	if (!npc || !CanAttach(seat))
		return false;

	m_seats[seat].occupant = npc;
	return true;
}

void CCarPassengers::Detach(CGameObject* npc)
{
	u16 const seat = SeatOf(npc);
	if (seat == u16(-1))
		return;

	m_seats[seat].occupant = nullptr;
}

void CCarPassengers::DetachAll()
{
	if (!m_inited)
		return;

	for (u16 i = 0; i < (u16)m_seats.size(); ++i)
	{
		CGameObject* npc = m_seats[i].occupant;
		if (!npc)
			continue;

		//	Сначала освобождаем место, чтобы detach_Vehicle не рекурсировал
		m_seats[i].occupant = nullptr;

		if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(npc))
			stalker->detach_Vehicle();
	}
}

void CCarPassengers::ReleaseAll()
{
	if (!m_inited)
		return;

	for (SSeat& seat : m_seats)
	{
		CGameObject* npc = seat.occupant;
		seat.occupant = nullptr;

		if (!npc)
			continue;

		if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(npc))
			stalker->release_Vehicle();
	}
}

Fmatrix CCarPassengers::SeatTransform(u16 seat)
{
	Init();
	if (u32(seat) >= u32(m_seats.size()))
	{
		Fmatrix result;
		result.identity();
		return result;
	}

	return m_seats[seat].xform;
}

Fvector CCarPassengers::ExitPosition(u16 seat)
{
	Init();

	Fvector result;
	result.set(0.f, 0.f, 0.f);

	if (!m_car)
		return result;

	result.set(m_car->Position());
	if (u32(seat) >= u32(m_seats.size()))
		return result;

	//	Мировая позиция места пассажира
	Fmatrix seat_xform;
	seat_xform.mul_43(m_car->XFORM(), m_seats[seat].xform);

	//	Ищем ближайшую дверь машины – её точка выхода рассчитана для ГГ
	//	и гарантированно находится вне корпуса.
	float	best_distance = flt_max;
	bool	found = false;

	for (xr_map<u16, CCarDoor>::iterator i = m_car->m_doors.begin(); i != m_car->m_doors.end(); ++i)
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
	result.mad(OutwardDirection(m_car->XFORM().c, seat_xform.c, m_car->XFORM().i), 1.0f);
	return result;
}

Fvector CCarPassengers::ExitDirection(u16 seat)
{
	Init();

	if (!m_car)
	{
		Fvector north;
		north.set(0.f, 0.f, 1.f);
		return north;
	}

	Fmatrix seat_xform;
	if (u32(seat) < u32(m_seats.size()))
		seat_xform.mul_43(m_car->XFORM(), m_seats[seat].xform);
	else
		seat_xform.set(m_car->XFORM());

	return OutwardDirection(m_car->XFORM().c, seat_xform.c, m_car->XFORM().i);
}

void CCarPassengers::Update()
{
	if (!m_inited)
		return;

	for (SSeat& seat : m_seats)
	{
		if (!seat.occupant)
			continue;

		if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(seat.occupant))
			stalker->update_VehicleTransform();
	}
}

bool CCarPassengers::BoardNearby()
{
	if (!m_car || m_car->b_exploded || m_car->Destroyed())
		return false;

	if (EngineExternal()[EEngineExternalGame::EnableNPCCarPassengers] == false)
		return false;

	//	В сетевой игре пассажиры не синхронизируются
	if (!IsGameTypeSingle())
		return false;

	if (FirstFree() == u16(-1))
		return false;

	//	Радиус, в котором пешие НПС считаются "рядом с машиной"
	float const			board_distance	= 8.f;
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

		if (stalker->Position().distance_to(m_car->Position()) > board_distance)
			continue;

		//	в машину садятся только "свои"
		if (actor && stalker->is_relation_enemy(actor))
			continue;

		if (!stalker->attach_Vehicle(m_car))
			continue;

		boarded = true;

		if (FirstFree() == u16(-1))
			break;
	}

	return boarded;
}
