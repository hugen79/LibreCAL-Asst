// AV3629A 1.2.5: SPARSOLT + reciprocal transmission trace math.
#include "calworker.h"
#include "instrumentreader.h"
#include "scpi.h"
#include "serialcal.h"
#include "solver.h"
#include "thrucheck.h"
#include "noisolation.h"
#include <QThread>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace {
typedef std::vector<Complex> Trace;
const char *const sp[] = {"S11", "S21", "S12", "S22"};
const char *const stds[] = {"OPEN", "SHORT", "LOAD"};
void need(bool ok, const QString &why) { if (!ok) throw why; }
bool isOn(QString s) {
    s = s.toUpper();
    need(s=="ON" || s=="OFF" || s=="1" || s=="0", "Invalid switch reply: "+s);
    return s=="ON" || s=="1";
}
QString encode(const Trace &a) {
    QStringList f;
    for (Complex z : a) {
        need(std::abs(z)<1e6, "Invalid coefficient");
        f << QString::number(z.real(),'e',11) << QString::number(z.imag(),'e',11);
    }
    return f.join(',');
}

class Hybrid {
    CalWorker &w;
    const CalWorker::Config &cfg;
    const std::atomic<bool> &stop;
    Scpi v;
    SerialCal cal;
    QString name[4], original, backup, serialError;
    bool touched=false, relay=false, connected=true, continuous=false;
    int step=-1;
    std::vector<double> freq;
    Trace truth[2][3], thru[4], term[12], divisor[2];
    double worst=0;

    void checkpoint() { need(!stop.load(), "Calibration stopped"); }
    void settle(int ms) {
        for (; ms>0; ms-=100) { checkpoint(); QThread::msleep(std::min(100,ms)); }
    }
    QString q(const QString &s) {
        const QString a=v.query(s);
        need(!a.isEmpty(), "No reply: "+s);
        return a;
    }
    void check(const QString &s) {
        const QString e=q("SYST:ERR?");
        need(e.startsWith("0,") || e.startsWith("+0,") || e=="0", s.left(45)+": "+e);
    }
    void send(const QString &s, int ms=150) {
        need(v.write(s), "Write failed: "+s.left(45));
        QThread::msleep(ms);
        check(s);
    }
    void sync(const QString &s) {
        checkpoint();
        need(v.write(s) && q("*OPC?")=="1", "Operation failed: "+s);
        check(s);
    }
    void select(const QString &s) {
        send("CALC1:PAR:SEL \""+s+"\"",60);
        need(q("CALC1:PAR:SEL?")==s, "Selection mismatch: "+s);
    }
    void correction(bool on) {
        if (isOn(q("SENS1:CORR:STAT?"))!=on) send(on?"SENS1:CORR:STAT ON":"SENS1:CORR:STAT OFF",250);
        need(isOn(q("SENS1:CORR:STAT?"))==on,"Correction switch mismatch");
    }
    Trace read(const QString &key) {
        const QStringList a=q("CALC1:DATA? "+key).split(',');
        check(key); need(a.size()==cfg.points*2,"Invalid array: "+key);
        Trace result;
        for (int j=0;j<a.size();j+=2) {
            bool r,i;
            Complex z(a[j].toDouble(&r),a[j+1].toDouble(&i));
            need(r && i && std::abs(z)<1e20,"Invalid complex value: "+key);
            result.push_back(z);
        }
        return result;
    }
    void routing() {
        bool ok=true;
        for (QChar c : QString("SFSFFS")+QString(12,'S')) {
            const QString a=q(c=='S'?"CALC1:DATA? SDATA":"CALC1:DATA? FDATA");
            ok &= a.count(',')+1 == (c=='S'?2:1)*cfg.points;
        }
        check("data routing");
        need(ok, "AV3629A SCPI parameter delay / 参数错位，请重启分析仪程序");
    }
    void layout() {
        const ChannelJob j=InstrumentReader::inspect3629(v);
        need(j.points==cfg.points && j.ifbw==cfg.ifbw && j.startHz==cfg.startHz && j.stopHz==cfg.stopHz,
             "Sweep changed. Read settings again.");
        const QStringList cat=q("CALC1:PAR:CAT?").split(',');
        need(cat.size()==8,"Unexpected trace count");
        for (int k=0;k<4;++k) {
            const int pos=cat.indexOf(sp[k]);
            need(pos>0 && pos%2==1,"Missing trace");
            const QString n=cat[pos-1];
            need(QRegExp("[A-Za-z0-9_.-]+").exactMatch(n) && (name[k].isEmpty() || n==name[k]),"Unsafe or changed trace name");
            name[k]=n;
        }
    }
    QStringList files() {
        const QString dir=q("MMEM:CDIR?");
        need(!dir.contains('"') && !dir.contains(';') && !dir.contains('\r') && !dir.contains('\n'),"Invalid memory path");
        const QString list=q("MMEM:CAT? \""+dir+"\""); check("memory catalogue");
        return list.split(',');
    }
    QString save(const QString &prefix) {
        const QString file=prefix+QUuid::createUuid().toString().mid(1,8).toUpper()+".cst";
        need(!files().contains(file,Qt::CaseInsensitive),"CST already exists");
        send("MMEM:STOR '"+file+"'",1500);
        need(q("*OPC?")=="1" && files().contains(file,Qt::CaseInsensitive),"CST save not confirmed: "+file);
        emit w.log("AV3629A CST: "+file);
        return file;
    }
    CoeffTable reference(const QString &key,int width) {
        checkpoint();
        const CoeffTable t=cal.coefficients("FACTORY",key);
        need(serialError.isEmpty() && t.size()>1,"Bad FACTORY data: "+key+serialError);
        double last=-1;
        for (const auto &row:t) {
            need(row.size()==width && row[0]>last,"Invalid grid: "+key);
            for (double d:row) need(std::isfinite(d),"Invalid FACTORY value");
            last=row[0];
        }
        need(t.first()[0]<=freq.front() && last>=freq.back(),"Sweep outside FACTORY data");
        return t;
    }
    void prepare() {
        need(cfg.channel==1 && cfg.port==1024 && cfg.ports=="1,2" && cfg.coefficientSet=="FACTORY", "AV3629A: CH1, TCP 1024, FACTORY, ports 1,2 only");
        QObject::connect(&v,&Scpi::error,[this](const QString &){connected=false;});
        need(v.connectSocket(cfg.host,1024,60000),"AV3629A connection failed");
        const QString id=q("*IDN?");
        need(Scpi::isAv3629A(id) && id==cfg.expectedIdn,"AV3629A instrument changed");
        check("instrument"); layout(); checkpoint();
        continuous=isOn(q("INIT:CONT?"));
        need(q("TRIG:SOUR?").toUpper().startsWith("IMM"),"Select immediate trigger / 请设置立即触发");
        original=q("CALC1:PAR:SEL?");
        const QString error=q("SYST:ERR?");
        if (error.startsWith("1870,")) original=name[0];
        need(std::find(name,name+4,original)!=name+4,"Select a CH1 trace");
        for (int i=0;i<cfg.points;++i) freq.push_back(cfg.startHz+(cfg.stopHz-cfg.startHz)*i/(cfg.points-1));
        QObject::connect(&cal,&SerialCal::error,[this](const QString &s){serialError=s;});
        need(cal.open(cfg.serialPort) && cal.identify().startsWith("LibreCAL,") && cal.temperatureStable(),"LibreCAL not ready / 请等待温度稳定");
        const QStringList states=cal.portStates();
        need(states.size()==4 && states.count("NONE")==4,"Release all LibreCAL ports first / 请先释放所有端口");
        emit w.log("AV3629A CH1: reading FACTORY / 读取标准件数据");
        for (int p=0;p<2;++p) for (int k=0;k<3;++k)
            truth[p][k]=interpCoeff(reference(SerialCal::coefficientName(stds[k],p+1,0),3),freq);
        const CoeffTable table=reference("P12_THROUGH",9);
        for (int i=0;i<4;++i) thru[i]=interpCoeff(table,freq,i);
        layout();
        for (int i=0;i<4;++i) {
            select(name[i]);
            need(q("CALC1:FORM?").toUpper().startsWith("MLOG"),"Set all four traces to log magnitude / 请使用对数幅度");
            const QString math=q("CALC1:MATH:FUNC?").toUpper();
            need(math.startsWith("NORM") || ((i==1 || i==2) && math.startsWith("DIV")),"Unexpected trace math");
        }
        select(original);routing();checkpoint();backup=save("B29");touched=true;
        send("INIT:CONT OFF");need(!isOn(q("INIT:CONT?")),"Cannot hold sweep");correction(false);
        for (int i=1;i<=2;++i) {select(name[i]);send("CALC1:MATH:FUNC NORM");}
    }
    // port 0 = same standard on both ports, 1/2 = native directional standard.
    void connectStd(QString s,int port=0) {
        checkpoint();relay=true;cal.release();
        if (s=="THROUGH") cal.setPort(1,s,2);
        else for (int i=1;i<=2;++i) if (!port || i==port) cal.setPort(i,s);
        const QStringList st=cal.portStates();
        need(serialError.isEmpty() && st.size()==4,"LibreCAL relay: "+serialError);
        for (int i=1;i<=2;++i) {
            QString expected=port && port!=i ? "NONE" : s;
            if (s=="THROUGH") expected=i==1?"THROUGH 2":"THROUGH 1";
            need(st[i-1]==expected,"LibreCAL relay mismatch: "+s);
        }
        settle(2000);
    }
    Trace trace(int i) {select(name[i]);return read("SDATA");}
    void throughSweep() {
        for (int attempt=1; attempt<=3; ++attempt) {
            sync("INIT1:IMM");
            const Trace forward=trace(1), reverse=trace(2);
            const QString weak=weakThru(freq, forward, reverse);
            if (weak.isEmpty()) return;
            const QString msg="AV3629A "+cfg.host+" CH1 THRU: "+weak;
            need(attempt<3,msg+". Check IP and LibreCAL P1/P2 / 请核对仪器地址与射频接线");
            emit w.log(msg+". Holding THRU, rescan / 保持直通并重新扫描");
            settle(500);
        }
    }
    void acquire() {
        Trace measured[2][3];
        for (int k=0;k<3;++k) {
            step=k;emit w.stepStart(k);emit w.log(QString("CH1 P1 + P2: ")+stds[k]);
            connectStd(stds[k]);sync("INIT1:IMM");
            for (int p=0;p<2;++p) measured[p][k]=trace(p*3);
            emit w.stepDone(k,true);step=-1;
        }
        for (int p=0;p<2;++p) {
            Trace *m=measured[p], *r=truth[p], *t=term+6*p;
            need(solveOnePort(m[0],m[1],m[2],r[0],r[1],r[2],t[0],t[1],t[2]),"OSL solve failed");
            for (Complex z:t[2]) need(std::abs(z)>.01,"Check OSL cable connection");
        }
        step=3;emit w.stepStart(step);connectStd("THROUGH");throughSweep();
        for (int p=0;p<2;++p) {
            Trace *t=term+6*p, tx=trace(1+p);
            // The module's two LOADs share a switch network. Their feedthrough
            // is not VNA crosstalk. Solve tracking from the unmodified through.
            t[3]=NoIsolation::zeros(freq.size());
            Trace &a=thru[3*p], &b=thru[1+p], &c=thru[2-p], &d=thru[3-3*p];
            need(solveLoadMatch(trace(3*p),t[0],t[1],t[2],a,b,c,d,t[4]) &&
                 solveTransTracking(tx,a,b,c,d,t[1],t[4],t[5]),"Through solve failed");
            for (size_t j=0;j<freq.size();++j)
                need(std::abs(t[5][j])>.01 && std::abs(t[5][j])<100,
                     QString("AV3629A %1 %2 tracking invalid @ %3 Hz; check OSL/THRU")
                     .arg(cfg.host,sp[p+1]).arg(freq[j],0,'g',12));
        }
        emit w.stepDone(step,true);step=-1;
    }
    void native() {
        step=4;emit w.stepStart(step);emit w.log("AV3629A: SOLT, EX=0 / 不使用 LibreCAL 双负载作隔离校正");
        layout();select(name[0]);routing();checkpoint();
        send("SENS1:CORR:ISOL OFF");send("SENS1:CORR:COLL:METH SPARSOLT");
        need(!isOn(q("SENS1:CORR:ISOL?")),"Cannot disable isolation acquisition");
        send("SENS1:CORR:COLL:CKIT:SEL 9");send("SENS1:CORR:TST OFF");
        need(q("SENS1:CORR:COLL:METH?")=="SPARSOLT" && q("SENS1:CORR:COLL:CKIT?").toInt()==9,"Invalid native SOLT kit");
        for (int p=0;p<2;++p) {
            send(p?"SENS1:CORR:SFOR OFF":"SENS1:CORR:SFOR ON");
            for (int k=0;k<3;++k) {
                connectStd(stds[k],p+1);select(name[0]);sync(QString("SENS1:CORR:COLL STAN%1").arg(k+1));
            }
        }
        send("SENS1:CORR:TST ON");connectStd("THROUGH");select(name[0]);sync("SENS1:CORR:COLL STAN4");
        select(name[0]);
        sync("SENS1:CORR:COLL:SAVE");settle(2000);check("native save");
        need(isOn(q("SENS1:CORR:STAT?")) && q("SENS1:CORR:COLL:METH?")=="SPARSOLT","Native SOLT failed");
        connectStd("THROUGH");throughSweep();
        for (int i=1;i<=2;++i) {
            double sum=0;for (Complex z:trace(i)) sum+=std::abs(z-Complex(1));
            need(sum/freq.size()<.05,"Native through check failed");
        }
        emit w.stepDone(step,true);step=-1;
    }
    void compare(const Trace &a,const Trace &b) {
        need(a.size()==b.size(),"Readback size mismatch");
        for (size_t j=0;j<a.size();++j) need(std::abs(a[j]-b[j])<1e-6,"Coefficient readback mismatch");
    }
    void upload(const Trace *rows) {
        correction(false);select(name[2]);routing();
        for (int k=0;k<12;++k) {
            checkpoint();const QString key=QString("SCORR%1").arg(k+1);
            send("CALC1:DATA "+key+","+encode(rows[k]));compare(read(key),rows[k]);
        }
        routing();
        for (const QString &n:name) {checkpoint();select(n);send("SENS1:CORR:COLL:APPLy");}
        correction(true);select(name[2]);
        for (int k=0;k<12;++k) {
            const Trace actual=read(QString("SCORR%1").arg(k+1));
            if (k==3 || k==9) need(NoIsolation::cleared(actual,freq.size()),"Nonzero isolation term");
            compare(actual,rows[k]);
        }
    }
    void balance() {
        step=5;emit w.stepStart(step);emit w.log("AV3629A: reverse tracking probe / 反向跟踪测量");
        correction(false);sync("INIT1:IMM");const Trace raw=trace(2);
        Trace unit[12];for (int k=0;k<12;++k) unit[k].assign(freq.size(),Complex(k%3==2?1:0));
        upload(unit);sync("INIT1:IMM");const Trace normalized=trace(2);
        // Preserve S21*S12 and both match denominators; SDATA remains scaled.
        for (size_t j=0;j<freq.size();++j) {
            need(std::abs(raw[j])>.01 && std::abs(normalized[j])>.01,"Invalid reverse probe");
            const Complex g=term[11][j]*normalized[j]/raw[j];
            need(std::abs(g)>.1 && std::abs(g)<5,"Unsafe reverse scale");
            term[5][j]*=g;divisor[0].push_back(1.0/g);divisor[1].push_back(g);
        }
        upload(term);
        for (int p=0;p<2;++p) {
            select(name[p+1]);send("CALC1:MATH:MEM");send("CALC1:DATA SMEM,"+encode(divisor[p]),300);
            compare(read("SMEM"),divisor[p]);send("CALC1:MATH:FUNC DIV");
            need(q("CALC1:MATH:FUNC?").toUpper().startsWith("DIV"),"DIV not active");
        }
        emit w.stepDone(step,true);step=-1;
    }
    void verify() {
        step=6;emit w.stepStart(step);emit w.log("AV3629A: checking OSL and through (EX=0) / 强制校验，不扣除模块泄漏");
        for (int k=0;k<3;++k) {
            connectStd(stds[k]);sync("INIT1:IMM");
            for (int p=0;p<2;++p) {
                const Trace a=trace(3*p), tx=trace(1+p);
                for (size_t j=0;j<a.size();++j) {
                    worst=std::max(worst,std::abs(a[j]-truth[p][k][j]));
                    need(std::abs(tx[j]/divisor[p][j])<.05,"Unexpected transmission during OSL; check relay state");
                }
            }
        }
        connectStd("THROUGH");throughSweep();
        for (int i=0;i<4;++i) {
            Trace a=trace(i);double peak=0;
            need(isOn(q("SENS1:CORR:STAT?")),"Correction inactive");
            if (i==1 || i==2) {
                compare(read("SMEM"),divisor[i-1]);
                const QStringList db=q("CALC1:DATA? FDATA").split(',');
                send("CALC1:FORM PHAS",250);
                const QStringList ph=q("CALC1:DATA? FDATA").split(',');send("CALC1:FORM MLOG",250);
                need(db.size()==cfg.points && ph.size()==cfg.points,"Missing display data");
                for (int j=0;j<cfg.points;++j) {
                    a[j]/=divisor[i-1][j];bool ok1,ok2;
                    const double mag=db[j].toDouble(&ok1), angle=ph[j].toDouble(&ok2);
                    need(ok1 && ok2 && std::abs(std::polar(std::pow(10.,mag/20.),angle*std::acos(-1.)/180.)-a[j])<.001,
                         "Display/complex mismatch");
                }
            }
            for (size_t j=0;j<a.size();++j) peak=std::max(peak,std::abs(a[j]-thru[i][j]));
            emit w.log(QString("%1 THRU max |dS| = %2").arg(sp[i]).arg(peak));worst=std::max(worst,peak);
        }
        need(worst<=.05,QString("Verification failed: max |dS| %1").arg(worst));
        layout();checkpoint();select(original);send(continuous?"INIT:CONT ON":"INIT:CONT OFF");
        need(isOn(q("INIT:CONT?"))==continuous,"Cannot restore sweep");
        emit w.stepDone(step,true);step=-1;
    }
public:
    Hybrid(CalWorker &worker,const CalWorker::Config &c,const std::atomic<bool> &s):w(worker),cfg(c),stop(s) {}
    void run() {
        QString failure, result;
        try {
            prepare();acquire();native();balance();verify();
            const QString file=save("LC29");
            result=QString("AV3629A CH1 SOLT + DIV OK · max |dS| %1 · %2").arg(worst).arg(file);
        } catch (const QString &e) {failure=e;}
          catch (const std::exception &e) {failure=QString::fromLocal8Bit(e.what());}
        if (step>=0) emit w.stepDone(step,false);
        if (relay) {
            cal.release();
            if (cal.portStates().count("NONE")!=4) failure+=" Check LibreCAL relays.";
        }
        cal.close();
        if (!failure.isEmpty() && touched) {
            try {
                need(connected,"Transport lost");
                send("MMEM:LOAD '"+backup+"'",4000);
                need(q("*OPC?")=="1","Recall not confirmed");
                failure+=" Backup recalled; verify before use: "+backup;
            } catch (const QString &e) {failure+=" Check VNA manually: "+e+". Backup: "+backup;}
        }
        v.close();if (!failure.isEmpty()) emit w.error(failure);
        emit w.finished(failure.isEmpty(),failure.isEmpty()?result:failure);
    }
};
}

void CalWorker::runAv3629() { Hybrid(*this,cfg,stopped).run(); }
