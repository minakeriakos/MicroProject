#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
/* Win32's registry type macro collides with the simulator's register enum. */
#undef REG_NONE
#include "starter.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <ctype.h>

enum { UI_OPEN=101, UI_STEP, UI_RESET, UI_RUN, UI_MODE, UI_APPLY, UI_VIEW, UI_SETTINGS, UI_TIMING };
typedef struct { InstructionId id; Pc pc; Cycle issue, start, end, write; bool flushed; } Timing;
typedef struct {
    SimState *sim;
    Program *program;
    HWND output, step, reset, run, mode, settings, diagram, toggle;
    bool graphical, settings_hidden, timing_view;
    HWND header, settings_button, timing_button;
    Timing *history; size_t history_count, history_capacity; bool history_lost;
    char path[MAX_PATH];
    SimConfig config;
    unsigned counter;
    size_t hits, misses;
} App;

static void append(char *buffer, size_t capacity, size_t *used, const char *format, ...)
{
    if (*used >= capacity-1) return;
    va_list args;
    va_start(args, format);
    int n=vsnprintf(buffer+*used,capacity-*used,format,args);
    va_end(args);
    if(n>=0) { size_t available=capacity-*used-1; *used+=(size_t)n<available?(size_t)n:available; }
}
static const char *unit_name(UnitKind u)
{
    const char *names[]={"FP Add","FP Multiply","Integer","Branch","Load Buffer","Store Buffer"};
    return (unsigned)u<UNIT_COUNT?names[u]:"Unknown";
}
static const char *status_name(SlotStatus s)
{
    switch(s) {
    case SLOT_FREE:return "Free"; case SLOT_HELD:return "Held";
    case SLOT_WAITING:return "Waiting"; case SLOT_EXECUTING:return "Executing";
    case SLOT_WAITING_FOR_CDB:return "Waiting CDB"; default:return "Unknown";
    }
}
static const char *stall_name(StallReason s)
{
    switch(s) {
    case STALL_NO_SLOT:return "No free slot"; case STALL_OPERAND:return "Operand not ready";
    case STALL_MEMORY_ORDER:return "Memory order"; case STALL_MEMORY_PORT:return "Memory port";
    case STALL_UNRESOLVED_BRANCH:return "Unresolved branch"; case STALL_IN_ORDER:return "In-order stall";
    default:return "-";
    }
}
static void reg_name(RegisterRef r,char *out,size_t n)
{
    if(r.bank==REG_NONE) snprintf(out,n,"-");
    else snprintf(out,n,"%c%u",r.bank==REG_FP?'F':'R',(unsigned)r.index);
}
static void instruction_text(const Instruction *in,char *out,size_t n)
{
    char d[16],a[16],b[16];
    reg_name(in->dst,d,sizeof d); reg_name(in->src[0],a,sizeof a); reg_name(in->src[1],b,sizeof b);
    const char *op=isa_opcode_name(in->opcode);
    switch(in->opcode) {
    case OP_ADDI:case OP_SUBI: snprintf(out,n,"%s %s, %s, #%" PRId64,op,d,a,in->immediate);break;
    case OP_LW:case OP_LD:case OP_L_S:case OP_L_D: snprintf(out,n,"%s %s, %" PRId64 "(%s)",op,d,in->immediate,a);break;
    case OP_SW:case OP_SD:case OP_S_S:case OP_S_D: snprintf(out,n,"%s %s, %" PRId64 "(%s)",op,b,in->immediate,a);break;
    case OP_BEQ:case OP_BNE: snprintf(out,n,"%s %s, %s, PC %zu",op,a,b,in->target);break;
    case OP_BEQZ:case OP_BNEZ: snprintf(out,n,"%s %s, PC %zu",op,a,in->target);break;
    default: snprintf(out,n,"%s %s, %s, %s",op,d,a,b);break;
    }
}
static void value_text(Value v,char *out,size_t n)
{
    if(v.kind==VALUE_FP) snprintf(out,n,"%.6g",v.as.fp);
    else if(v.kind==VALUE_INT) snprintf(out,n,"%" PRId64,(int64_t)v.as.integer_bits);
    else snprintf(out,n,"-");
}

static void station_name(UnitKind unit, size_t slot, char *out, size_t n)
{
    const char prefixes[] = "AMIBLS";
    snprintf(out, n, "%c%zu", (unsigned)unit < UNIT_COUNT ? prefixes[unit] : '?', slot + 1);
}
static void tag_text(const CycleSnapshot *v, InstructionId id, char *out, size_t n)
{
    if (!id) { snprintf(out,n,"0"); return; }
    if (v->mode == MODE_TOMASULO) {
        for (size_t i=0;i<v->slot_count;i++) {
            const SlotView *s=&v->slots[i];
            if (s->status != SLOT_FREE && s->id == id) {
                station_name(s->unit,s->slot,out,n); return;
            }
        }
    }
    snprintf(out,n,"#%" PRIu64,id);
}
static void bus_text(const CycleSnapshot *v, char *out, size_t n)
{
    for (size_t i=0;i<v->event_count;i++) {
        const CycleEvent *e=&v->events[i];
        if (e->kind != EVENT_CDB_WRITE) continue;
        char tag[48], value[48];
        if (e->detail.writeback.station_known)
            station_name(e->detail.writeback.unit,e->detail.writeback.slot,tag,sizeof tag);
        else snprintf(tag,sizeof tag,"#%" PRIu64,e->id);
        value_text(e->detail.writeback.value,value,sizeof value);
        snprintf(out,n,"Tag: %s | Value: %s | ID: %" PRIu64,tag,value,e->id);
        return;
    }
    snprintf(out,n,"Idle");
}

/* Dashboard: native GDI, using only the public simulator snapshot. */
#define INK RGB(15,23,42)
#define MUTED RGB(100,116,139)
#define BG RGB(241,245,249)
#define WHITE RGB(255,255,255)
#define BLUE RGB(37,99,235)
static void card(HDC dc,int x,int y,int w,int h,COLORREF c)
{
    HBRUSH brush=CreateSolidBrush(c); HPEN pen=CreatePen(PS_SOLID,1,c);
    HGDIOBJ ob=SelectObject(dc,brush),op=SelectObject(dc,pen);
    RoundRect(dc,x,y,x+w,y+h,12,12);
    SelectObject(dc,ob);SelectObject(dc,op);DeleteObject(brush);DeleteObject(pen);
}
static void label(HDC dc,int x,int y,int w,int h,const char *s,int size,int bold,COLORREF c)
{
    HFONT f=CreateFontA(-size,0,0,0,bold?FW_SEMIBOLD:FW_NORMAL,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,"Segoe UI");
    HGDIOBJ old=SelectObject(dc,f);RECT r={x,y,x+w,y+h};
    SetBkMode(dc,TRANSPARENT);SetTextColor(dc,c);
    DrawTextA(dc,s,-1,&r,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
    SelectObject(dc,old);DeleteObject(f);
}
static void wire(HDC dc,int x,int y,int a,int b,COLORREF c)
{
    HPEN p=CreatePen(PS_SOLID,2,c);HGDIOBJ old=SelectObject(dc,p);
    MoveToEx(dc,x,y,NULL);LineTo(dc,a,b);SelectObject(dc,old);DeleteObject(p);
}
static void arrow(HDC dc,int x,int y,int end,COLORREF c)
{
    wire(dc,x,y,x,end,c);wire(dc,x-4,end-6,x,end,c);wire(dc,x+4,end-6,x,end,c);
}
static COLORREF slot_color(SlotStatus s)
{
    switch(s){case SLOT_EXECUTING:return RGB(239,246,255);case SLOT_WAITING:return RGB(255,251,235);case SLOT_WAITING_FOR_CDB:return RGB(220,252,231);case SLOT_HELD:return RGB(243,232,255);default:return BG;}
}
static COLORREF accent(SlotStatus s)
{
    switch(s){case SLOT_EXECUTING:return BLUE;case SLOT_WAITING:return RGB(146,64,14);case SLOT_WAITING_FOR_CDB:return RGB(22,101,52);case SLOT_HELD:return RGB(107,33,168);default:return MUTED;}
}
static int group_height(const CycleSnapshot *v,UnitKind u)
{
    int h=40;for(size_t i=0;i<v->slot_count;i++)if(v->slots[i].unit==u)h+=132;return h+8;
}
static void group(HDC dc,App *app,const CycleSnapshot *v,UnitKind u,int x,int y,int w)
{
    char t[256],a[48],b[48];int h=group_height(v,u);
    card(dc,x,y,w,h,WHITE);label(dc,x+12,y+5,w-24,28,unit_name(u),17,1,INK);y+=38;
    for(size_t i=0;i<v->slot_count;i++){
        const SlotView *sl=&v->slots[i];if(sl->unit!=u)continue;
        int sh=sl->status==SLOT_FREE?28:126;COLORREF ac=accent(sl->status);
        card(dc,x+8,y,w-16,sh,slot_color(sl->status));
        station_name(sl->unit,sl->slot,a,sizeof a);
        snprintf(t,sizeof t,"%s  |  %s",a,status_name(sl->status));
        label(dc,x+18,y+2,w-36,22,t,13,1,ac);
        if(sl->status!=SLOT_FREE){
            const Instruction *in=program_instruction_at(app->program,sl->pc);
            if(in)instruction_text(in,t,sizeof t);else strcpy(t,"-");
            label(dc,x+18,y+24,w-36,24,t,17,1,INK);
            value_text(sl->operand[0].value,a,sizeof a);value_text(sl->operand[1].value,b,sizeof b);
            if(sl->operand[0].producer) strcpy(a,"-");
            if(sl->operand[1].producer) strcpy(b,"-");
            const char *names[]={"Vj","Vk","Qj","Qk"};char vals[4][48];
            snprintf(vals[0],48,"%s",a);snprintf(vals[1],48,"%s",b);
            tag_text(v,sl->operand[0].producer,vals[2],48);tag_text(v,sl->operand[1].producer,vals[3],48);
            for(int j=0;j<4;j++){int xx=x+18+j*(w-36)/4;label(dc,xx,y+49,(w-36)/4,18,names[j],14,1,MUTED);label(dc,xx,y+68,(w-36)/4,23,vals[j],18,1,INK);}
            if(sl->address_known)snprintf(a,sizeof a," | Address %" PRIu64,sl->address);else a[0]=0;
            snprintf(t,sizeof t,"Busy: Yes | ID: %" PRIu64 " | Left: %" PRIu64 "%s",sl->id,sl->execution_cycles_left,a);
            label(dc,x+18,y+94,w-36,20,t,14,0,MUTED);
            if(sl->status==SLOT_EXECUTING && (unsigned)sl->opcode<OP_COUNT){Cycle total=app->config.latency[sl->opcode];if(total){double f=1.0-(double)sl->execution_cycles_left/(double)total;if(f<0)f=0;if(f>1)f=1;card(dc,x+18,y+118,w-36,4,RGB(219,234,254));if(f>0)card(dc,x+18,y+118,(int)((w-36)*f),4,BLUE);}}
        }y+=132;
    }
}
/* Regular mode: display actual scheduler phases, not invented IF/ID/MEM stages. */
static int pipeline_lane(const SlotView *s)
{
    if(s->status==SLOT_WAITING) return 0;
    if(s->status==SLOT_EXECUTING) return 1;
    if(s->status==SLOT_WAITING_FOR_CDB) return 2;
    return -1;
}
static void regular_diagram(HWND w,HDC dc,RECT r,App *app,const CycleSnapshot *v,int width)
{
    char t[256],ins[160],val[48];
    int col=(width-48)/2, rx=32+col, top=64, qh=264;
    int count[3]={0};
    for(size_t i=0;i<v->slot_count;i++){int k=pipeline_lane(&v->slots[i]);if(k>=0)count[k]++;}
    int max=count[0];if(count[1]>max)max=count[1];if(count[2]>max)max=count[2];if(max<1)max=1;
    int y=top+qh+48, laneh=48+max*94, by=y+laneh+38, bottom=by+260;
    SCROLLINFO si={.cbSize=sizeof si,.fMask=SIF_RANGE|SIF_PAGE,.nMin=0,.nMax=bottom,.nPage=(UINT)r.bottom};
    SetScrollInfo(w,SB_VERT,&si,TRUE);SetViewportOrgEx(dc,0,-GetScrollPos(w,SB_VERT),NULL);
    card(dc,16,top,col,qh,WHITE);label(dc,28,top+8,col-24,26,"Instruction queue",19,1,INK);
    for(size_t i=0;i<v->queue_count&&i<8;i++){
        instruction_text(&v->queue[i].instruction,t,sizeof t);
        if(i==0)card(dc,26,top+40+(int)i*25,col-20,24,RGB(219,234,254));
        label(dc,36,top+40+(int)i*25,col-40,24,t,15,0,INK);
    }
    snprintf(t,sizeof t,"%zu entries",v->queue_count);label(dc,28,top+qh-23,col-24,20,t,12,0,MUTED);
    card(dc,rx,top,col,qh,WHITE);label(dc,rx+12,top+8,col-24,26,"Register file",19,1,INK);
    label(dc,rx+14,top+38,col/3,20,"Register",13,1,MUTED);label(dc,rx+col/3,top+38,col/3,20,"Value",13,1,MUTED);label(dc,rx+2*col/3,top+38,col/3-12,20,"Pending ID",13,1,MUTED);
    for(int i=0;i<6;i++){
        int j=i==0?1:i==1?2:i==2?0:i==3?2:i==4?4:6;
        const RegisterView *reg=i<2?&v->integer[j]:&v->fp[j];int yy=top+60+i*25;
        snprintf(t,sizeof t,"%c%d",i<2?'R':'F',j);label(dc,rx+14,yy,col/4,23,t,15,1,INK);
        value_text(reg->value,val,sizeof val);label(dc,rx+col/3,yy,col/3,23,val,15,0,INK);
        snprintf(t,sizeof t,"%" PRIu64,reg->producer);label(dc,rx+2*col/3,yy,col/3-12,23,t,15,0,reg->producer?RGB(146,64,14):MUTED);
    }
    int lw=(width-64)/3;
    const char *titles[]={"Issued / waiting","Execution","Awaiting writeback"};
    SlotStatus states[]={SLOT_WAITING,SLOT_EXECUTING,SLOT_WAITING_FOR_CDB};
    int cx=16+lw/2;
    wire(dc,16+col/2,top+qh,16+col/2,y-18,MUTED);wire(dc,16+col/2,y-18,cx,y-18,MUTED);arrow(dc,cx,y-18,y-3,MUTED);
    for(int k=0;k<3;k++){
        int x=16+k*(lw+16);card(dc,x,y,lw,laneh,WHITE);label(dc,x+12,y+5,lw-24,30,titles[k],18,1,INK);
        if(!count[k])label(dc,x+12,y+44,lw-24,30,"Empty",15,0,MUTED);
        InstructionId last=0;
        for(int n=0;n<count[k];n++){
            const SlotView *sl=NULL;
            for(size_t i=0;i<v->slot_count;i++){const SlotView *a=&v->slots[i];if(pipeline_lane(a)==k&&a->id>last&&(!sl||a->id<sl->id))sl=a;}
            if(!sl)break;
            last=sl->id;
            int yy=y+40+n*94;card(dc,x+8,yy,lw-16,86,slot_color(states[k]));
            const Instruction *in=program_instruction_at(app->program,sl->pc);if(in)instruction_text(in,ins,sizeof ins);else strcpy(ins,"-");
            snprintf(t,sizeof t,"ID: %" PRIu64 " | %s",sl->id,unit_name(sl->unit));label(dc,x+16,yy+4,lw-32,20,t,13,1,accent(states[k]));
            label(dc,x+16,yy+24,lw-32,26,ins,16,1,INK);
            if(k==1)snprintf(t,sizeof t,"Left: %" PRIu64,sl->execution_cycles_left);else if(k==2)strcpy(t,"Execution complete");else strcpy(t,"Waiting to start");
            label(dc,x+16,yy+54,lw-32,24,t,14,0,MUTED);
        }
        if(k<2){int xx=x+lw,yy=y+22;wire(dc,xx,yy,xx+16,yy,MUTED);wire(dc,xx+10,yy-4,xx+16,yy,MUTED);wire(dc,xx+10,yy+4,xx+16,yy,MUTED);}
    }
    arrow(dc,16+2*(lw+16)+lw/2,y+laneh,by,MUTED);
    card(dc,16,by,width-32,62,RGB(30,41,59));label(dc,30,by+4,width-60,26,"In-order writeback",19,1,WHITE);
    strcpy(t,"Idle");for(size_t i=0;i<v->event_count;i++){const CycleEvent *e=&v->events[i];if(e->kind==EVENT_CDB_WRITE){value_text(e->detail.writeback.value,val,sizeof val);snprintf(t,sizeof t,"ID: %" PRIu64 " | Value: %s",e->id,val);break;}}
    label(dc,30,by+30,width-60,24,t,16,1,WHITE);
    int edge=width-6;wire(dc,width-16,by+30,edge,by+30,MUTED);wire(dc,edge,by+30,edge,top+qh/2,MUTED);wire(dc,edge,top+qh/2,rx+col,top+qh/2,MUTED);
    y=by+74;card(dc,16,y,width-32,58,WHITE);strcpy(t,"Issue: no stall reported");
    for(size_t i=0;i<v->event_count;i++){const CycleEvent *e=&v->events[i];if(e->kind==EVENT_ISSUE_STALL){snprintf(t,sizeof t,"Issue stalled | PC: %zu | %s",e->pc,stall_name(e->stall));break;}}
    label(dc,30,y+4,width-60,48,t,17,1,INK);
    y+=70;card(dc,16,y,width-32,58,WHITE);snprintf(t,sizeof t,"Cache hits: %zu   |   Cache misses: %zu",app->hits,app->misses);label(dc,30,y+4,width-60,48,t,17,1,INK);
    SetViewportOrgEx(dc,0,0,NULL);card(dc,0,0,width,54,BG);card(dc,16,6,width-32,42,RGB(30,41,59));
    snprintf(t,sizeof t,"Cycle: %" PRIu64 "  |  Regular pipeline  |  %s",v->cycle,v->halted?"Halted":"Ready");label(dc,30,6,width-60,42,t,24,1,WHITE);
}

static LRESULT CALLBACK diagram_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    if(msg==WM_VSCROLL){SCROLLINFO si={.cbSize=sizeof si,.fMask=SIF_ALL};GetScrollInfo(w,SB_VERT,&si);int pos=si.nPos;switch(LOWORD(wp)){case SB_LINEUP:pos-=40;break;case SB_LINEDOWN:pos+=40;break;case SB_PAGEUP:pos-=(int)si.nPage;break;case SB_PAGEDOWN:pos+=(int)si.nPage;break;case SB_THUMBTRACK:pos=si.nTrackPos;break;}SetScrollPos(w,SB_VERT,pos,TRUE);InvalidateRect(w,NULL,FALSE);return 0;}
    if(msg==WM_MOUSEWHEEL){int pos=GetScrollPos(w,SB_VERT)-GET_WHEEL_DELTA_WPARAM(wp);SetScrollPos(w,SB_VERT,pos,TRUE);InvalidateRect(w,NULL,FALSE);return 0;}
    if(msg!=WM_PAINT)return DefWindowProcA(w,msg,wp,lp);
    PAINTSTRUCT ps;HDC dc=BeginPaint(w,&ps);RECT r;GetClientRect(w,&r);HBRUSH bg=CreateSolidBrush(BG);FillRect(dc,&r,bg);DeleteObject(bg);
    App *app=(App *)GetWindowLongPtrA(GetParent(w),GWLP_USERDATA);
    int width=r.right<760?760:r.right;int col=(width-48)/2;char t[256],val[48];
    if(!app||!app->sim){label(dc,24,30,width-48,40,"Open an assembly file to begin",24,1,INK);EndPaint(w,&ps);return 0;}
    const CycleSnapshot *v=sim_snapshot(app->sim);
    if(v->mode==MODE_IN_ORDER){regular_diagram(w,dc,r,app,v,width);EndPaint(w,&ps);return 0;}
    UnitKind units[]={BUFFER_STORE,BUFFER_LOAD,STATION_FP_ADD,STATION_FP_MUL,STATION_INT,STATION_BRANCH};
    int top=64, qh=264;
    int result_y[3]; int y=top+qh+34;int rows[3];for(int k=0;k<3;k++){int a=group_height(v,units[2*k]),b=group_height(v,units[2*k+1]);rows[k]=a>b?a:b;}
    int bottom=y+rows[0]+rows[1]+rows[2]+3*84+240;
    SCROLLINFO si={.cbSize=sizeof si,.fMask=SIF_RANGE|SIF_PAGE,.nMin=0,.nMax=bottom,.nPage=(UINT)r.bottom};SetScrollInfo(w,SB_VERT,&si,TRUE);SetViewportOrgEx(dc,0,-GetScrollPos(w,SB_VERT),NULL);
    card(dc,16,top,col,qh,WHITE);label(dc,28,top+8,col-24,26,"Instruction queue",19,1,INK);
    for(size_t i=0;i<v->queue_count&&i<8;i++){instruction_text(&v->queue[i].instruction,t,sizeof t);if(i==0)card(dc,26,top+40+(int)i*25,col-20,24,RGB(219,234,254));label(dc,36,top+40+(int)i*25,col-40,24,t,15,0,INK);}
    snprintf(t,sizeof t,"%zu entries | Details for full queue",v->queue_count);label(dc,28,top+qh-23,col-24,20,t,12,0,MUTED);
    int rx=32+col;card(dc,rx,top,col,qh,WHITE);label(dc,rx+12,top+8,col-24,26,"Register file",19,1,INK);
    label(dc,rx+14,top+38,col-28,20,"Register                  Value                 Qi",13,1,MUTED);
    for(int i=0;i<5;i++){int j=i==0?1:i==1?2:i==2?0:i==3?4:6;const RegisterView *reg=i<2?&v->integer[j]:&v->fp[j];value_text(reg->value,val,sizeof val);int yy=top+60+i*25;label(dc,rx+14,yy,col/4,23,(snprintf(t,sizeof t,"%c%d",i<2?'R':'F',j),t),15,1,INK);label(dc,rx+col/3,yy,col/3,23,val,15,0,INK);tag_text(v,reg->producer,t,sizeof t);label(dc,rx+2*col/3,yy,col/3-12,23,t,15,0,reg->producer?RGB(146,64,14):MUTED);}
    wire(dc,16+col/2,top+qh,16+col/2,y-16,MUTED);wire(dc,rx+col/2,top+qh,rx+col/2,y-16,MUTED);wire(dc,16+col/2,y-16,rx+col/2,y-16,MUTED);arrow(dc,width/2,y-16,y-3,MUTED);
    const char *fu[]={"Memory / Cache","FP Adder","FP Multiplier","Integer ALU","Branch Unit"};
    for(int k=0;k<3;k++){
        group(dc,app,v,units[2*k],16,y,col);
        group(dc,app,v,units[2*k+1],rx,y,col);
        int fy=y+rows[k]+12;
        for(int j=0;j<2;j++){
            int x=j?rx:16, cx=x+col/2;
            arrow(dc,cx,y+group_height(v,units[2*k+j]),fy,MUTED);
            if(k==0){wire(dc,cx,fy,width/2,fy,MUTED);continue;}
            bool running=false;
            for(size_t i=0;i<v->slot_count;i++)if(v->slots[i].unit==units[2*k+j]&&v->slots[i].status==SLOT_EXECUTING)running=true;
            card(dc,x,fy,col,42,running?RGB(219,234,254):WHITE);
            label(dc,x+12,fy+4,col-24,34,fu[2*k+j-1],16,1,INK);
        }
        if(k==0){arrow(dc,width/2,fy,fy+8,MUTED);card(dc,width/2-col/2,fy+8,col,34,WHITE);label(dc,width/2-col/2+12,fy+8,col-24,34,fu[0],16,1,INK);}
        result_y[k]=fy+42;
        y=fy+72;
    }
    if(v->mode==MODE_TOMASULO){
        int by=y+84;
        /* Result path returns to the register file along the right edge. */
        int trunk=width/2;
        wire(dc,trunk,result_y[0],trunk,by,MUTED);
        for(int k=1;k<3;k++){
            int yy=result_y[k]+8;
            int cx=16+col/2;
            wire(dc,cx,result_y[k],cx,yy,MUTED);wire(dc,cx,yy,trunk,yy,MUTED);
            if(k==1){cx=rx+col/2;wire(dc,cx,result_y[k],cx,yy,MUTED);wire(dc,cx,yy,trunk,yy,MUTED);}
        }
        arrow(dc,trunk,by-10,by,MUTED);
        card(dc,16,by,width-32,56,RGB(30,41,59));
        label(dc,30,by+5,width-60,24,"Common Data Bus (CDB)",18,1,WHITE);
        bus_text(v,t,sizeof t);
        label(dc,30,by+29,width-60,20,t,15,1,RGB(203,213,225));
        int edge=width-6;
        wire(dc,width-16,by+28,edge,by+28,MUTED);
        wire(dc,edge,by+28,edge,top+qh/2,MUTED);
        wire(dc,edge,top+qh/2,rx+col,top+qh/2,MUTED);
        wire(dc,rx+col,top+qh/2,rx+col+6,top+qh/2-5,MUTED);
        wire(dc,rx+col,top+qh/2,rx+col+6,top+qh/2+5,MUTED);
        y=by+72;
    }else y+=76;
    size_t active=0;for(size_t i=0;i<v->slot_count;i++)if(v->slots[i].status!=SLOT_FREE)active++;size_t nums[]={app->hits,app->misses,active};const char *names[]={"Cache hits","Cache misses","Active stations"};int sw=(width-48)/3;for(int k=0;k<3;k++){int x=16+k*(sw+8);card(dc,x,y,sw,66,WHITE);label(dc,x+12,y+5,sw-24,20,names[k],13,0,MUTED);snprintf(t,sizeof t,"%zu",nums[k]);label(dc,x+12,y+26,sw-24,34,t,24,1,INK);}
    SetViewportOrgEx(dc,0,0,NULL);
    card(dc,0,0,width,54,BG);
    card(dc,16,6,width-32,42,RGB(30,41,59));
    snprintf(t,sizeof t,"Cycle: %" PRIu64 "  |  %s",v->cycle,v->halted?"Halted":"Ready");
    label(dc,30,6,width-60,42,t,24,1,WHITE);
    EndPaint(w,&ps);return 0;
}
static void show_error(HWND w,const SimError *e)
{
    char text[256];
    if(e->source_line) snprintf(text,sizeof text,"Line %zu: %s",e->source_line,e->message);
    else snprintf(text,sizeof text,"%s",e->message);
    MessageBoxA(w,text,"Simulator Error",MB_OK|MB_ICONERROR);
}
/* Settings use key=value lines. Missing keys retain the starter defaults. */
static void default_settings(App *app)
{
    SimConfig c=starter_config(); char text[8192]={0};size_t used=0;
    append(text,sizeof text,&used,"; Edit values, then Apply / Restart\r\n; Instruction latencies\r\n");
    for(int i=0;i<OP_COUNT;i++) append(text,sizeof text,&used,"%s=%" PRIu64 "\r\n",isa_opcode_name((Opcode)i),c.latency[i]);
    append(text,sizeof text,&used,"\r\n; Station and buffer capacities\r\n");
    for(int i=0;i<UNIT_COUNT;i++) append(text,sizeof text,&used,"%s=%zu\r\n",unit_name((UnitKind)i),c.capacity[i]);
    append(text,sizeof text,&used,"Queue=%zu\r\n\r\n; Cache settings (bytes / cycles)\r\nCache size=%zu\r\nBlock size=%zu\r\nHit latency=%" PRIu64 "\r\nMiss penalty=%" PRIu64 "\r\n",c.queue_capacity,c.memory.cache_bytes,c.memory.block_bytes,c.memory.hit_latency,c.memory.miss_penalty);
    append(text,sizeof text,&used,"\r\n; Initial registers (R0 stays zero)\r\n");
    for(int i=0;i<32;i++) append(text,sizeof text,&used,"R%d=0\r\n",i);
    for(int i=0;i<32;i++) append(text,sizeof text,&used,"F%d=0.0\r\n",i);
    SetWindowTextA(app->settings,text);
}
static char *trim(char *s)
{
    while(isspace((unsigned char)*s)) s++;
    size_t n=strlen(s);while(n && isspace((unsigned char)s[n-1])) s[--n]=0;
    return s;
}
static bool number(const char *s,uint64_t *out)
{
    char *end;errno=0;
    if(!*s || *s=='-') return false;
    unsigned long long v=strtoull(s,&end,10);
    if(errno || *end || end==s) return false;
    *out=(uint64_t)v;return true;
}
static bool read_settings(HWND w,App *app,SimConfig *c,SimInitialState *initial)
{
    char text[16384];
    if(GetWindowTextLengthA(app->settings)>=(int)sizeof text) return false;
    GetWindowTextA(app->settings,text,sizeof text);
    *c=starter_config();c->initial_branch_counter=BR_STRONGLY_TAKEN;
    c->mode=SendMessageA(app->mode,CB_GETCURSEL,0,0)==1?MODE_IN_ORDER:MODE_TOMASULO;
    *initial=(SimInitialState){0};
    for(char *line=strtok(text,"\r\n");line;line=strtok(NULL,"\r\n")) {
        char *key=trim(line);if(!*key || *key==';') continue;
        char *eq=strchr(key,'=');if(!eq) goto invalid;
        *eq=0;key=trim(key);char *val=trim(eq+1);uint64_t v=0;bool found=false;
        if((key[0]=='R'||key[0]=='F') && isdigit((unsigned char)key[1])) {
            uint64_t idx;if(!number(key+1,&idx)||idx>=32) goto invalid;
            char *end;errno=0;
            if(key[0]=='F') {double f=strtod(val,&end);if(errno||end==val||*end||!isfinite(f)) goto invalid;initial->fp[idx]=f;}
            else {if(*val=='-') {long long x=strtoll(val,&end,10);if(errno||end==val||*end) goto invalid;v=(uint64_t)x;} else if(!number(val,&v)) goto invalid;
                if (idx == 0 && v != 0) {
                    goto invalid;
                }

initial->integer[idx] = v;
}
            continue;
        }
        if(!number(val,&v)) goto invalid;
        for(int i=0;i<OP_COUNT;i++) if(strcmp(key,isa_opcode_name((Opcode)i))==0) {if(!v||v>100000) goto invalid;c->latency[i]=v;found=true;break;}
        if(found) continue;
        for(int i=0;i<UNIT_COUNT;i++) if(strcmp(key,unit_name((UnitKind)i))==0) {if(!v||v>128) goto invalid;c->capacity[i]=(size_t)v;found=true;break;}
        if(found) continue;
        if(!strcmp(key,"Queue") && v>0 && v<=128) c->queue_capacity=(size_t)v;
        else if(!strcmp(key,"Cache size") && v>0 && v<=4096) c->memory.cache_bytes=(size_t)v;
        else if(!strcmp(key,"Block size") && v>0 && v<=4096) c->memory.block_bytes=(size_t)v;
        else if(!strcmp(key,"Hit latency") && v>0 && v<=100000) c->memory.hit_latency=v;
        else if(!strcmp(key,"Miss penalty") && v<=100000) c->memory.miss_penalty=v;
        else goto invalid;
        continue;
invalid: {
            char msg[256];snprintf(msg,sizeof msg,"Invalid setting: %.180s",key);
            MessageBoxA(w,msg,"Configuration",MB_OK|MB_ICONERROR);return false;
        }
    }
    if(c->memory.cache_bytes%c->memory.block_bytes!=0) {MessageBoxA(w,"Cache size must be a multiple of block size.","Configuration",MB_OK|MB_ICONERROR);return false;}
    return true;
}
/* Display the current simulator snapshot. */
static void show_timing(App *app);
static void render(App *app)
{
    char header[512], busline[256];
    if(app->sim){const CycleSnapshot *snap=sim_snapshot(app->sim);bus_text(snap,busline,sizeof busline);
        snprintf(header,sizeof header,"%s | Cycle: %" PRIu64 " | %s\r\n%s: %s",snap->mode==MODE_TOMASULO?"Tomasulo":"Regular Pipeline",snap->cycle,snap->halted?"Halted":"Ready",snap->mode==MODE_TOMASULO?"CDB":"Writeback",busline);
    }else strcpy(header,"Open an assembly file to begin");
    SetWindowTextA(app->header,header);
    InvalidateRect(app->diagram,NULL,FALSE);
    if(!app->sim) {SetWindowTextA(app->output,"Edit settings on the left, then open an assembly file.");return;}
    const CycleSnapshot *v=sim_snapshot(app->sim);
    size_t cap=262144,used=0;char *text=calloc(cap,1);if(!text)return;
#define A(...) append(text,cap,&used,__VA_ARGS__)
    A("%s | Cycle %" PRIu64 " | %s\r\n",v->mode==MODE_TOMASULO?"Tomasulo":"Regular Pipeline",v->cycle,v->halted?"Halted":"Ready");
    A("File: %s\r\nCache hits: %zu | misses: %zu\r\n",app->path,app->hits,app->misses);
    A("Branch counter (last resolved / initial): %u%u\r\n",(app->counter>>1)&1,app->counter&1);
    if(v->pending_branch.id) A("Pending branch ID %" PRIu64 ": %s, next PC %zu\r\n",v->pending_branch.id,v->pending_branch.predicted_taken?"Taken":"Not taken",v->pending_branch.predicted_next);
    A("\r\nINSTRUCTION QUEUE\r\n");
    for(size_t i=0;i<v->queue_count;i++){char ins[128];instruction_text(&v->queue[i].instruction,ins,sizeof ins);A("PC %-5zu %s\r\n",v->queue[i].pc,ins);}
    if(!v->queue_count) A("Empty\r\n");
    A("\r\nRESERVATION STATIONS / BUFFERS (or pipeline slot view)\r\n");
    A("%-15s %-4s %-12s %-8s %-6s %-10s %-10s %-6s %-6s %-7s %s\r\n","Unit","Slot","Status","Op","ID","Vj","Vk","Qj","Qk","Left","Address");
    for(size_t i=0;i<v->slot_count;i++){
        const SlotView *s=&v->slots[i];char a[32],b[32],addr[32]="-",ins[128]="-",name[32],qj[32],qk[32];
        station_name(s->unit,s->slot,name,sizeof name);tag_text(v,s->operand[0].producer,qj,sizeof qj);tag_text(v,s->operand[1].producer,qk,sizeof qk);
        if(s->status!=SLOT_FREE){const Instruction *in=program_instruction_at(app->program,s->pc);if(in)instruction_text(in,ins,sizeof ins);}
        value_text(s->operand[0].value,a,sizeof a);value_text(s->operand[1].value,b,sizeof b);
        if(s->status==SLOT_FREE||s->operand[0].producer) strcpy(a,"-");
        if(s->status==SLOT_FREE||s->operand[1].producer) strcpy(b,"-");
        if(s->status!=SLOT_FREE&&s->address_known) snprintf(addr,sizeof addr,"%" PRIu64,s->address);
        A("%-15s %-4s %-12s %-8s %-6" PRIu64 " %-10s %-10s %-6s %-6s" " %-7" PRIu64 " %s\r\n",unit_name(s->unit),name,status_name(s->status),s->status==SLOT_FREE?"-":isa_opcode_name(s->opcode),s->id,a,b,qj,qk,s->execution_cycles_left,addr);
        if(s->status!=SLOT_FREE) A("    Instruction: %s\r\n",ins);
    }
    char bus[256];bus_text(v,bus,sizeof bus);A("\r\nWRITEBACK: %s\r\n",bus);
    A("\r\nCYCLE EVENTS\r\n");
    for(size_t i=0;i<v->event_count;i++){
        const CycleEvent *e=&v->events[i];A("%s | PC %zu | ID %" PRIu64,starter_event_name(e->kind),e->pc,e->id);
        if(e->stall!=STALL_NONE) A(" | %s",stall_name(e->stall));
        if(e->kind==EVENT_CACHE_ACCESS) A(" | hits %zu misses %zu",e->detail.cache.hits,e->detail.cache.misses);
        if(e->kind==EVENT_BRANCH_PREDICT) A(" | predicted %s",e->detail.prediction.predicted_taken?"Taken":"Not taken");
        if(e->kind==EVENT_BRANCH_RESOLVE) {const BranchResolution *r=&e->detail.resolution;A(" | actual %s | %s | bits %u%u | next PC %zu",r->actual_taken?"Taken":"Not taken",r->mispredicted?"Mispredicted":"Correct",((unsigned)r->updated_counter>>1)&1,(unsigned)r->updated_counter&1,r->correct_next);}
        A("\r\n");
    }
    A("\r\nINTEGER REGISTERS (value / producer)\r\n");
    for(size_t i=0;i<32;i++){char tag[48];tag_text(v,v->integer[i].producer,tag,sizeof tag);A("R%-2zu %20" PRId64 " / %-8s%s",i,(int64_t)v->integer[i].value.as.integer_bits,tag,i%2?"\r\n":"   ");}
    A("\r\nFP REGISTERS (value / producer)\r\n");
    for(size_t i=0;i<32;i++){char tag[48];tag_text(v,v->fp[i].producer,tag,sizeof tag);A("F%-2zu %20.8g / %-8s%s",i,v->fp[i].value.as.fp,tag,i%2?"\r\n":"   ");}
    A("\r\nCACHE | %zu lines | %zu bytes per block\r\n",v->cache_count,v->cache_block_bytes);
    for(size_t i=0;i<v->cache_count;i++){
        const CacheLineView *l=&v->cache[i];A("Line %zu | %s",i,l->valid?"Valid":"Invalid");
        if(l->valid){A(" | Base %" PRIu64 " | ",l->block_base);for(size_t j=0;j<v->cache_block_bytes;j++) A("%02X ",(unsigned)l->bytes[j]);}A("\r\n");
    }
    A("\r\nBACKING MEMORY (hex bytes in address order / double)\r\n");
    for(size_t a=0;a<app->config.memory.backing_bytes;a+=8){uint8_t bytes[8];if(!sim_read_memory(app->sim,(Address)a,bytes,8))break;uint64_t bits=0;double d;A("%4zu-%-4zu  ",a,a+7);for(size_t j=0;j<8;j++){bits|=(uint64_t)bytes[j]<<(8*j);A("%02X ",(unsigned)bytes[j]);}memcpy(&d,&bits,8);A(" | %.8g\r\n",d);}
#undef A
    SetWindowTextA(app->output,text);free(text);
    EnableWindow(app->step,!v->halted);EnableWindow(app->run,!v->halted);EnableWindow(app->reset,TRUE);
    if(app->timing_view)show_timing(app);
}
static void clear_stats(App *app){app->history_count=0;app->history_lost=false;app->hits=app->misses=0;app->counter=BR_STRONGLY_TAKEN;}
static bool load_program(HWND w,App *app,const char *path)
{
    SimConfig c;SimInitialState initial;SimError e={0};
    if(!read_settings(w,app,&c,&initial))return false;
    double values[]={4,2,3,6,5,10,7,8,9,9};uint8_t bytes[80];
    for(size_t i=0;i<10;i++){uint64_t bits;memcpy(&bits,&values[i],8);for(size_t j=0;j<8;j++)bytes[i*8+j]=(uint8_t)(bits>>(8*j));}
    initial.memory_bytes=bytes;initial.memory_count=sizeof bytes;
    Program *p=program_load_file(path,&e);if(!p){show_error(w,&e);return false;}
    SimState *next=sim_create(&c,p,&initial,&e);if(!next){program_destroy(p);show_error(w,&e);return false;}
    program_destroy(app->program);app->program=p;
    sim_destroy(app->sim);app->sim=next;app->config=c;
    if(path!=app->path) snprintf(app->path,sizeof app->path,"%s",path);
    clear_stats(app);render(app);return true;
}
static void open_program(HWND w,App *app)
{
    char path[MAX_PATH]={0};OPENFILENAMEA d={.lStructSize=sizeof d,.hwndOwner=w,.lpstrFilter="Assembly and text files\0*.asm;*.txt\0All files\0*.*\0",.lpstrFile=path,.nMaxFile=MAX_PATH,.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR};
    if(GetOpenFileNameA(&d)) load_program(w,app,path);
}
static void record_timing(App *app,const CycleSnapshot *v)
{
    for(size_t i=0;i<v->event_count;i++){
        const CycleEvent *e=&v->events[i]; if(!e->id)continue;
        Timing *t=NULL;
        for(size_t j=app->history_count;j>0;j--)if(app->history[j-1].id==e->id){t=&app->history[j-1];break;}
        if(!t && (e->kind==EVENT_ISSUE||e->kind==EVENT_HELD)){
            if(app->history_count==app->history_capacity){size_t n=app->history_capacity?app->history_capacity*2:128;Timing *p=realloc(app->history,n*sizeof *p);if(!p){app->history_lost=true;continue;}app->history=p;app->history_capacity=n;}
            t=&app->history[app->history_count++];*t=(Timing){.id=e->id,.pc=e->pc,.issue=v->cycle};
        }
        if(!t)continue;
        switch(e->kind){case EVENT_EXEC_START:if(!t->start)t->start=v->cycle;break;case EVENT_EXEC_COMPLETE:t->end=v->cycle;break;case EVENT_CDB_WRITE:case EVENT_STORE_COMMIT:case EVENT_BRANCH_RESOLVE:t->write=v->cycle;break;case EVENT_FLUSH:t->flushed=true;break;default:break;}
    }
}
static void cycle_text(Cycle c,char *out,size_t n){if(c)snprintf(out,n,"%" PRIu64,c);else snprintf(out,n,"-");}
static void show_timing(App *app)
{
    size_t cap=262144,used=0;char *text=calloc(cap,1);if(!text)return;
    append(text,cap,&used,"INSTRUCTION TIMING HISTORY\r\n%s\r\n",app->history_lost?"Warning: some history could not be allocated.":"");
    append(text,cap,&used,"%-8s %-36s %-8s %-8s %-8s %-8s %s\r\n","ID","Instruction","Issue","Start","End","Finish","Status");
    for(size_t i=0;i<app->history_count;i++){Timing *t=&app->history[i];char ins[128]="-",a[24],b[24],c[24],d[24];const Instruction *in=program_instruction_at(app->program,t->pc);if(in)instruction_text(in,ins,sizeof ins);cycle_text(t->issue,a,sizeof a);cycle_text(t->start,b,sizeof b);cycle_text(t->end,c,sizeof c);cycle_text(t->write,d,sizeof d);append(text,cap,&used,"%-8" PRIu64 " %-36s %-8s %-8s %-8s %-8s %s\r\n",t->id,ins,a,b,c,d,t->flushed?"Flushed":t->write?"Finished":"Pending");if(used>cap-512){append(text,cap,&used,"Display limit reached.\r\n");break;}}
    SetWindowTextA(app->output,text);free(text);app->timing_view=true;app->graphical=false;ShowWindow(app->diagram,SW_HIDE);ShowWindow(app->output,SW_SHOW);SetWindowTextA(app->toggle,"Architecture");
}
static bool advance(HWND w,App *app)
{
    SimError e={0};if(!app->sim||sim_snapshot(app->sim)->halted)return false;
    SimStepResult result=sim_step(app->sim,&e);
    if(result==SIM_STEP_ERROR){render(app);EnableWindow(app->step,FALSE);EnableWindow(app->run,FALSE);show_error(w,&e);return false;}
    const CycleSnapshot *v=sim_snapshot(app->sim);
    record_timing(app,v);
    for(size_t i=0;i<v->event_count;i++){const CycleEvent *event=&v->events[i];if(event->kind==EVENT_CACHE_ACCESS){app->hits+=event->detail.cache.hits;app->misses+=event->detail.cache.misses;}if(event->kind==EVENT_BRANCH_RESOLVE)app->counter=(unsigned)event->detail.resolution.updated_counter;}
    return true;
}
static HWND button(HWND w,const char *label,int id,int x,int width)
{
    HWND h=CreateWindowA("BUTTON",label,WS_CHILD|WS_VISIBLE|WS_TABSTOP,x,8,width,28,w,(HMENU)(INT_PTR)id,NULL,NULL);SendMessageA(h,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);return h;
}
static HWND edit(HWND w,bool readonly)
{
    HWND h=CreateWindowExA(WS_EX_CLIENTEDGE,"EDIT","",WS_CHILD|WS_VISIBLE|WS_TABSTOP|WS_VSCROLL|WS_HSCROLL|ES_MULTILINE|ES_AUTOVSCROLL|ES_AUTOHSCROLL|(readonly?ES_READONLY:0),0,0,1,1,w,NULL,NULL,NULL);
    SendMessageA(h,WM_SETFONT,(WPARAM)GetStockObject(ANSI_FIXED_FONT),TRUE);SendMessageA(h,EM_SETLIMITTEXT,readonly?262143:16383,0);return h;
}
static LRESULT CALLBACK window_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    App *app=(App *)GetWindowLongPtrA(w,GWLP_USERDATA);
    switch(msg){
    case WM_CREATE:{app=((CREATESTRUCTA *)lp)->lpCreateParams;SetWindowLongPtrA(w,GWLP_USERDATA,(LONG_PTR)app);
        HWND open=button(w,"Open assembly",UI_OPEN,8,108);app->step=button(w,"Step cycle",UI_STEP,124,90);app->reset=button(w,"Reset",UI_RESET,222,80);app->run=button(w,"Run",UI_RUN,310,80);HWND apply=button(w,"Apply / Restart",UI_APPLY,398,120);
        app->mode=CreateWindowA("COMBOBOX","",WS_CHILD|WS_VISIBLE|WS_TABSTOP|CBS_DROPDOWNLIST,526,8,180,150,w,(HMENU)(INT_PTR)UI_MODE,NULL,NULL);
        SendMessageA(app->mode,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);SendMessageA(app->mode,CB_ADDSTRING,0,(LPARAM)"Tomasulo");SendMessageA(app->mode,CB_ADDSTRING,0,(LPARAM)"Regular Pipeline");SendMessageA(app->mode,CB_SETCURSEL,0,0);
        app->settings=edit(w,false);app->output=edit(w,true);if(!open||!apply||!app->step||!app->reset||!app->run||!app->mode||!app->settings||!app->output)return -1;
        app->diagram=CreateWindowA("TomasuloDiagram","",WS_CHILD|WS_VISIBLE|WS_VSCROLL,0,0,1,1,w,NULL,NULL,NULL);
        app->toggle=button(w,"Details",UI_VIEW,714,100);app->settings_button=button(w,"Hide settings",UI_SETTINGS,822,110);app->timing_button=button(w,"Timing",UI_TIMING,940,90);app->header=CreateWindowA("STATIC","",WS_CHILD|WS_VISIBLE|SS_LEFT,8,44,100,48,w,NULL,NULL,NULL);SendMessageA(app->header,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);if(!app->diagram||!app->toggle)return -1;app->graphical=true;ShowWindow(app->output,SW_HIDE);
        default_settings(app);EnableWindow(app->step,FALSE);EnableWindow(app->reset,FALSE);EnableWindow(app->run,FALSE);render(app);return 0;}
    case WM_SIZE:if(app&&app->output){int width=LOWORD(lp),height=HIWORD(lp),left=width/4;if(left<220)left=220;if(left>340)left=340;if(app->settings_hidden)left=0;int x=left?left+16:8;MoveWindow(app->header,8,44,width>16?width-16:1,48,TRUE);MoveWindow(app->settings,8,96,left,height>104?height-104:1,TRUE);MoveWindow(app->output,x,96,width>x+8?width-x-8:1,height>104?height-104:1,TRUE);MoveWindow(app->diagram,x,96,width>x+8?width-x-8:1,height>104?height-104:1,TRUE);}return 0;
    case WM_COMMAND:if(!app)break;switch(LOWORD(wp)){
        case UI_SETTINGS:{RECT r;app->settings_hidden=!app->settings_hidden;ShowWindow(app->settings,app->settings_hidden?SW_HIDE:SW_SHOW);SetWindowTextA(app->settings_button,app->settings_hidden?"Show settings":"Hide settings");GetClientRect(w,&r);SendMessageA(w,WM_SIZE,0,MAKELPARAM(r.right,r.bottom));return 0;}
        case UI_TIMING:if(app->sim)show_timing(app);return 0;
        case UI_VIEW:app->timing_view=false;app->graphical=!app->graphical;ShowWindow(app->diagram,app->graphical?SW_SHOW:SW_HIDE);ShowWindow(app->output,app->graphical?SW_HIDE:SW_SHOW);SetWindowTextA(app->toggle,app->graphical?"Details":"Architecture");render(app);return 0;
        case UI_OPEN:open_program(w,app);return 0;
        case UI_APPLY:if(app->path[0])load_program(w,app,app->path);else open_program(w,app);return 0;
        case UI_MODE:if(HIWORD(wp)==CBN_SELCHANGE&&app->path[0]&&!load_program(w,app,app->path))SendMessageA(app->mode,CB_SETCURSEL,app->config.mode==MODE_IN_ORDER?1:0,0);return 0;
        case UI_STEP:if(advance(w,app))render(app);return 0;
        case UI_RUN:if(app->sim){int i;for(i=0;i<10000;i++){if(!advance(w,app))break;if(sim_snapshot(app->sim)->halted)break;}if(i==10000||sim_snapshot(app->sim)->halted){render(app);if(i==10000)MessageBoxA(w,"Paused after 10000 cycles.","Cycle limit",MB_OK|MB_ICONWARNING);}}return 0;
        case UI_RESET:if(app->sim){SimError e={0};if(sim_reset(app->sim,&e)){clear_stats(app);render(app);}else show_error(w,&e);}return 0;
    }break;
    case WM_DESTROY:PostQuitMessage(0);return 0;
    }
    return DefWindowProcA(w,msg,wp,lp);
}
int WINAPI WinMain(HINSTANCE instance,HINSTANCE previous,LPSTR command_line,int show)
{
    (void)previous;(void)command_line;(void)show;
    const char name[]="TomasuloStarterWindow";
    WNDCLASSA wc={.lpfnWndProc=window_proc,.hInstance=instance,.hCursor=LoadCursor(NULL,IDC_ARROW),.hbrBackground=(HBRUSH)(COLOR_WINDOW+1),.lpszClassName=name};
    if(!RegisterClassA(&wc))return 1;
    WNDCLASSA diagram_class={.lpfnWndProc=diagram_proc,.hInstance=instance,.hCursor=LoadCursor(NULL,IDC_ARROW),.lpszClassName="TomasuloDiagram"};
    if(!RegisterClassA(&diagram_class))return 1;
    App app={0};HWND w=CreateWindowA(name,"Tomasulo and Regular Pipeline Simulator",WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,1200,800,NULL,NULL,instance,&app);if(!w)return 1;
    ShowWindow(w,SW_SHOWMAXIMIZED);MSG msg;BOOL status;while((status=GetMessageA(&msg,NULL,0,0))>0){TranslateMessage(&msg);DispatchMessageA(&msg);}free(app.history);sim_destroy(app.sim);program_destroy(app.program);return status<0?1:(int)msg.wParam;
}
