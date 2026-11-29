#include "BusinessStatistics.h"
#include "WorkbenchStyle.h"
#include <iostream>
#include <QLabel>
#include <QVBoxLayout>
#include <QTreeWidget>
#include <QHeaderView>
#include <QPainter>
#include <QMouseEvent>
#include <QJsonArray>
#include <QComboBox>
#include <QTabWidget>
#include <QTabBar>
#include <QToolButton>
#include <QToolTip>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QFocusEvent>
#include <QHideEvent>
#include <QFontMetrics>
#include <QSizePolicy>
#include <QLineEdit>
#include <QPushButton>
#include <QFocusEvent>
#include <QHideEvent>
#include <QLineEdit>
#include <QPushButton>
#include <QLocale>
#include <QElapsedTimer>
#include <QPainterPath>
#include <QLinearGradient>
#include <algorithm>
#include <cmath>
#include <limits>
namespace Manual {
namespace {
// 显示取六位有效数字；编辑和提交始终保留原始双精度文本。
class MarkerInput final : public QLineEdit {
public:
    explicit MarkerInput(QWidget* parent):QLineEdit(parent){connect(this,&QLineEdit::textEdited,this,[this](const QString& value){m_exact=value;});}
    void SetNumber(double value){m_exact=QString::number(value,'g',17);SetDisplay();}
    double GetNumber(bool* valid) const {auto number=m_exact.toDouble(valid);if(!*valid)number=QLocale().toDouble(m_exact,valid);return number;}
protected:
    void focusInEvent(QFocusEvent* event) override {QLineEdit::focusInEvent(event);setText(m_exact);}
    void focusOutEvent(QFocusEvent* event) override {QLineEdit::focusOutEvent(event);SetDisplay();}
private:
    QString m_exact;
    void SetDisplay(){bool valid=false;const auto number=GetNumber(&valid);auto locale=QLocale();if(!locale.zeroDigit().isDigit())locale=QLocale::c();const auto display=hasFocus()?m_exact:valid?locale.toString(number,'g',6):m_exact;if(text()!=display)setText(display);}
};
QJsonObject HistogramData(const std::vector<double>& counts,double low,double high,
    const QString& title,const QString& description,const QString& xUnit,const QString& yUnit)
{
    QJsonArray bins,edges;
    for(auto value:counts) bins.append(value);
    for(std::size_t i=0;i<=counts.size();++i) edges.append(low+(high-low)*i/counts.size());
    return {{"title",title},{"description",description},{"counts",bins},{"edges",edges},{"xUnit",xUnit},{"yUnit",yUnit}};
}
}
QJsonObject BuildHistogram(const std::vector<double>& values,const std::vector<double>& weights,
    const QString& title,const QString& description,const QString& xUnit,const QString& yUnit)
{
    double low=std::numeric_limits<double>::infinity(),high=-low;
    for(auto value:values) if(std::isfinite(value)){low=std::min(low,value);high=std::max(high,value);}
    if(!std::isfinite(low)) return {{"title",title},{"description",description+" · 无有效样本"}};
    if(low==high){const double half=std::max(0.5,std::abs(low)*1e-6);low-=half;high+=half;}
    std::vector<double> counts(180,0);
    for(std::size_t i=0;i<values.size();++i) if(std::isfinite(values[i])) {
        const auto bin=std::min<std::size_t>(counts.size()-1,static_cast<std::size_t>(std::max(0.0,(values[i]-low)/(high-low))*counts.size()));
        if(weights.empty()) counts[bin]+=1;
        else if(i<weights.size() && std::isfinite(weights[i]) && weights[i]>0) counts[bin]+=weights[i];
    }
    return HistogramData(counts,low,high,title,description,xUnit,yUnit);
}
class BusinessStatistics::Plot final : public QWidget {
public:
    explicit Plot(BusinessStatistics& owner):QWidget(&owner),m_owner(owner){setObjectName("businessHistogramPlot");setMinimumHeight(150);setMouseTracking(true);setFocusPolicy(Qt::StrongFocus);setAccessibleName("灰度直方图；方向键调整候选，Enter 提交，Esc 取消");}
    void ResetRange(){m_owner.CancelInteraction();m_hasRange=false;update();}
    void CancelInteraction()
    {
        m_dragKey.clear();
        m_dragMode.clear();
        m_pressBin = -1;
        m_dragSource = {};
        m_pressSource = {};
        const bool draggingTransfer = m_transferDrag >= 0;
        m_transferDrag = -1;
        if (draggingTransfer && m_owner.onTransferDragCancelled)
            m_owner.onTransferDragCancelled();
        update();
    }
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::UngrabMouse) CancelInteraction();
        return QWidget::event(event);
    }
    void ValidateMarkers(const QJsonArray& markers){if(m_dragKey.isEmpty())return;for(const auto item:markers){const auto marker=item.toObject();if(marker["key"].toString(marker["label"].toString())==m_dragKey && marker["editable"].toBool())return;}CancelInteraction();}
    QJsonObject SourceStamp() const{return GetSourceStamp();}
    QPointF MapTransferNode(int index) const{if(index<0 || index>=m_owner.m_transferNodes.size())return {};return TransferPoint(m_owner.m_transferNodes[index].toArray());}
    // 体素数量轴按图册用一位有效数字的 e 记法；小数量仍给普通数字。
    static QString FormatCount(double value,const QLocale& locale)
    {
        if(value<=0)return QStringLiteral("0");
        if(value>=1000){const auto exponent=std::floor(std::log10(value));
            const auto mantissa=std::trunc(value/std::pow(10.0,exponent));
            return QString("%1e%2").arg(static_cast<int>(mantissa)).arg(static_cast<int>(exponent));}
        return locale.toString(value,'g',4);
    }
protected:
    void paintEvent(QPaintEvent*) override {
        const auto colors=GetWorkbenchPlotColors();
        // Qt 5 的非十进制本地数字不连续（例如〇），避免刻度被映射成括号。
        auto locale=QLocale();if(!locale.zeroDigit().isDigit())locale=QLocale::c();
        QPainter painter(this); painter.fillRect(rect(),colors.surface); painter.setPen(colors.text);
        if(hasFocus()){painter.setPen(QPen(colors.marker,1,Qt::DashLine));painter.drawRect(rect().adjusted(1,1,-2,-2));painter.setPen(colors.text);}
        const auto counts=m_owner.m_data["counts"].toArray(),edges=m_owner.m_data["edges"].toArray();
        const auto comparison=m_owner.m_data["comparisonCounts"].toArray();
        if(counts.isEmpty() || edges.size()!=counts.size()+1){if(m_owner.m_state!=State::Loading)painter.drawText(rect(),Qt::AlignCenter,"暂无可用分布数据");return;}
        const auto area=GetPlotArea();if(area.width()<=0 || area.height()<=0)return;
        const int textHeight=fontMetrics().height()+2;
        const auto fullLow=edges.first().toDouble(),fullHigh=edges.last().toDouble();
        if(!(fullHigh>fullLow))return;
        if(m_edges!=edges){m_owner.CancelInteraction();m_edges=edges;m_hasRange=false;}
        const auto low=m_hasRange?m_low:fullLow,high=m_hasRange?m_high:fullHigh;
        double maximum=0;for(const auto value:counts) maximum=std::max(maximum,value.toDouble());
        for(const auto value:comparison)maximum=std::max(maximum,value.toDouble());
        // 纵轴单位置顶左；主图只有体素数量，不混入 TF alpha 第二纵轴。
        painter.drawText(QRectF(4,2,area.left()+area.width()-8,textHeight),Qt::AlignLeft|Qt::AlignVCenter,
            fontMetrics().elidedText(m_owner.m_data["yUnit"].toString(),Qt::ElideRight,std::max(1,int(area.left()+area.width()-12))));
        const int gridSteps=area.height()<90?2:3;
        for(int i=0;i<=gridSteps;++i){
            const auto y=area.bottom()-area.height()*i/gridSteps;
            painter.setPen(i==0?QPen(colors.grid,1,Qt::SolidLine):QPen(colors.grid,1,Qt::DashLine));
            painter.drawLine(QPointF(area.left(),y),QPointF(area.right(),y));
            painter.setPen(colors.text);
            painter.drawText(QRectF(area.left()-44,y-textHeight/2.,40,textHeight),Qt::AlignRight|Qt::AlignVCenter,FormatCount(maximum*i/gridSteps,locale));
        }
        for(int i=1;i<=2;++i){const auto x=area.left()+area.width()*i/3.;painter.setPen(QPen(colors.grid,1,Qt::DashLine));painter.drawLine(QPointF(x,area.top()),QPointF(x,area.bottom()));}
        // 主曲线用 bin 中心点连线闭合填充（连续面积），分箱少时也不出现分段柱与空隙。
        const auto span=high-low;painter.save();painter.setClipRect(area);
        const auto centerX=[&](int i){const auto center=(edges[i].toDouble()+edges[i+1].toDouble())*0.5;
            return area.left()+area.width()*(center-low)/span;};
        QPainterPath path;path.moveTo(area.left(),area.bottom());
        for(int i=0;i<counts.size();++i){
            const auto h=maximum>0 ? area.height()*counts[i].toDouble()/maximum : 0;
            path.lineTo(centerX(i),area.bottom()-h);
        }
        path.lineTo(area.right(),area.bottom());path.closeSubpath();
        // 灰度垂直渐变：顶部亮、底部暗，保持与图册/业务同类工具一致的填充观感。
        QLinearGradient fill(area.topLeft(),area.bottomLeft());
        fill.setColorAt(0,colors.series.lighter(140));fill.setColorAt(1,colors.series.darker(125));
        painter.fillPath(path,fill);
        painter.setPen(QPen(colors.series.lighter(130),1));painter.drawPath(path);
        // 比较分布仍用纹理柱，保持原来源对照口径。
        if(comparison.size()==counts.size())for(int i=0;i<counts.size();++i){
            const auto h=maximum>0?area.height()*comparison[i].toDouble()/maximum:0;
            const auto x=area.left()+area.width()*(edges[i].toDouble()-low)/span;
            const auto w=area.width()*(edges[i+1].toDouble()-edges[i].toDouble())/span;
            painter.setBrush(QBrush(colors.comparison,Qt::DiagCrossPattern));painter.setPen(QPen(colors.comparison,0.8));
            painter.drawRect(QRectF(x+w*0.5,area.bottom()-h,std::max(0.5,w*0.5-0.5),h));
        }
        painter.restore();
        // 传递函数折线：与直方图共用标量横轴，纵向表示不透明度；颜色只在节点与填充里表达。
        if(TransferActive()){
            const auto& nodes=m_owner.m_transferNodes;
            QPolygonF curve,areaFill;
            QLinearGradient nodeColors(area.topLeft(),area.topRight());
            const auto pointOf=[&](const QJsonArray& node) {
                const double scalar=node[0].toDouble();
                const double x=area.left()+area.width()*(scalar-low)/span;
                const double y=area.bottom()-qBound(0.0,node[4].toDouble(),1.0)*area.height();
                return QPointF(x,y);
            };
            for(int index=0;index<nodes.size();++index){
                const auto node=nodes[index].toArray();
                if(node.size()<5)continue;
                const auto point=pointOf(node);
                curve<<point;
                if(areaFill.isEmpty())areaFill<<QPointF(point.x(),area.bottom());
                areaFill<<point;
                const double t=qBound(0.0,node[0].toDouble()>=low && high>low ? (node[0].toDouble()-low)/span : 0.0,1.0);
                nodeColors.setColorAt(t,QColor::fromRgbF(qBound(0.0,node[1].toDouble(),1.0),
                    qBound(0.0,node[2].toDouble(),1.0),qBound(0.0,node[3].toDouble(),1.0),0.38));
            }
            if(curve.size()>=2){
                areaFill<<QPointF(curve.last().x(),area.bottom());
                painter.save();painter.setClipRect(area);
                painter.setPen(Qt::NoPen);painter.setBrush(nodeColors);painter.drawPolygon(areaFill);
                QColor lineColor=GetWorkbenchActiveViewColor().lighter(135);
                painter.setBrush(Qt::NoBrush);painter.setPen(QPen(lineColor,1.6));painter.drawPolyline(curve);
                painter.restore();
                painter.save();painter.setClipRect(area.adjusted(-7,-7,7,7));
                for(int index=0;index<nodes.size();++index){
                    const auto node=nodes[index].toArray();
                    if(node.size()<5)continue;
                    const auto center=pointOf(node);
                    const bool selected=index==m_owner.m_transferSelected;
                    const QRectF square(center-QPointF(4.5,4.5),QSizeF(9,9));
                    painter.setPen(QPen(selected?colors.marker:QColor(colors.surface.red()/3,colors.surface.green()/3,colors.surface.blue()/3),
                        selected?2:1));
                    painter.setBrush(QColor::fromRgbF(qBound(0.0,node[1].toDouble(),1.0),qBound(0.0,node[2].toDouble(),1.0),
                        qBound(0.0,node[3].toDouble(),1.0)));
                    painter.drawRect(square);
                    if(selected){
                        painter.setPen(QPen(colors.marker,1,Qt::DashLine));painter.setBrush(Qt::NoBrush);
                        painter.drawRect(QRectF(center-QPointF(8,8),QSizeF(16,16)));
                    }
                }
                painter.restore();
            }
            // 右侧不透明度刻度（0–100%），与左侧体素数量轴分开。
            painter.setPen(colors.text);
            painter.drawText(QRectF(area.right()+6,area.top()-textHeight-2,60,textHeight),
                Qt::AlignLeft|Qt::AlignBottom,"不透明度");
            for(int i=0;i<=4;++i){
                const double y=area.bottom()-area.height()*i/4.0;
                painter.setPen(QPen(colors.grid,1,Qt::DashLine));
                painter.drawLine(QPointF(area.right(),y),QPointF(area.right()+4,y));
                painter.setPen(colors.text);
                painter.drawText(QRectF(area.right()+7,y-textHeight/2.,40,textHeight),
                    Qt::AlignLeft|Qt::AlignVCenter,QString::number(i*25)+"%");
            }
        }
        // 横轴四个刻度：两端贴边，中间三等分。
        painter.setPen(colors.text);
        for(int i=0;i<=3;++i){
            const auto x=area.left()+area.width()*i/3.;const auto value=low+span*i/3.;
            // 两端标签的文本框分别贴住左右边缘，避免超出 dock 被裁掉。
            const auto box=i==0?QRectF(area.left(),area.bottom()+2,140,textHeight)
                :i==3?QRectF(area.right()-140,area.bottom()+2,140,textHeight)
                :QRectF(x-70,area.bottom()+2,140,textHeight);
            const int flag=i==0?Qt::AlignLeft:i==3?Qt::AlignRight:Qt::AlignHCenter;
            painter.drawText(box,flag|Qt::AlignTop,locale.toString(value,'g',4));
        }
        // 图册主图没有原始灰度回显行；完整统计窗口仍保留横轴单位。
        if(!m_owner.m_compact)painter.drawText(QRectF(area.left(),height()-textHeight,area.width(),textHeight),Qt::AlignCenter,m_owner.m_data["xUnit"].toString());
        // 标线：编辑态红实线（ISO）；窗口下/上限用蓝色折线与圆形手柄，阈值带用半透明色块。
        double windowLow=std::numeric_limits<double>::quiet_NaN(),windowHigh=windowLow;
        for(const auto marker:m_owner.m_data["markers"].toArray()){
            const auto item=marker.toObject();if(item["tone"].toString()!="window")continue;
            const auto value=item["value"].toDouble();
            if(std::isnan(windowLow))windowLow=value;
            else if(std::isnan(windowHigh)||value>windowHigh){windowHigh=value;}
        }
        if(std::isnan(windowHigh)&&!std::isnan(windowLow)){windowHigh=windowLow;windowLow=std::numeric_limits<double>::quiet_NaN();}
        if(!std::isnan(windowLow)&&!std::isnan(windowHigh)&&windowHigh>windowLow && high>low){
            const auto xl=area.left()+area.width()*(windowLow-low)/span;
            const auto xr=area.left()+area.width()*(windowHigh-low)/span;
            QColor band=colors.comparison;band.setAlpha(42);
            painter.save();painter.setClipRect(area);
            painter.fillRect(QRectF(xl,area.top(),xr-xl,area.height()),band);
            painter.restore();
            // 顶部折线连接两个圆形手柄，表达“窗口下限/上限”。
            painter.setPen(QPen(colors.comparison,1.2));
            painter.drawLine(QPointF(xl,area.top()+6),QPointF(xr,area.top()+6));
        }
        // 标签按行分配空位，逐个检查与已有标签矩形是否相交，避免标线密集时文字重叠。
        std::vector<std::vector<QRectF>> labelLanes;
        if(high>low) for(const auto marker:m_owner.m_data["markers"].toArray()) {
            const auto item=marker.toObject();const auto key=item["key"].toString(item["label"].toString());const bool candidate=key==m_dragKey;
            // 传递函数节点由折线覆盖层绘制，不再作为全高标线参与标签排布。
            if(key.startsWith("transfer:"))continue;
            const auto value=candidate?m_candidate:item["value"].toDouble();if(value<low || value>high)continue;
            const auto x=area.left()+area.width()*(value-low)/span;const bool editable=item["editable"].toBool();
            const auto toneName=item["tone"].toString();
            const bool derived=toneName=="comparison";
            const bool windowMark=toneName=="window";
            const auto tone=windowMark||derived?colors.comparison:editable?colors.marker:colors.text;
            QPen pen(tone);pen.setStyle(windowMark||editable||derived?Qt::SolidLine:Qt::DashLine);painter.setPen(pen);painter.drawLine(QPointF(x,area.top()),QPointF(x,area.bottom()));
            // 传输函数窗口选中的节点：加粗竖线并画选中框，便于与窗口选择对应。
            if(item["selected"].toBool()){painter.setPen(QPen(colors.marker,2));painter.drawLine(QPointF(x,area.top()),QPointF(x,area.bottom()));
                painter.setBrush(Qt::NoBrush);painter.drawRect(QRectF(x-5,area.top(),10,10));painter.setPen(pen);}
            if(windowMark){painter.setBrush(colors.comparison);painter.setPen(Qt::NoPen);painter.drawEllipse(QPointF(x,area.top()+6),4,4);painter.setPen(pen);}
            // ISO 等可编辑标线只保留细竖线与文字，不再绘制顶端方块；窗口上下限仍用圆手柄。
            // 标签与数值分开排：宽度不足时只省略冗余标签，数值始终完整显示。
            const auto labelText=item["label"].toString();
            const auto valueText=locale.toString(value,'g',5);
            const auto legend=labelText.isEmpty()?valueText:labelText+" "+valueText;
            const auto legendWidth=fontMetrics().horizontalAdvance(legend);
            // 靠右边缘的标线把文字画在左侧，避免“材料”等右端标记的标签被裁掉。
            double labelX=legendWidth+8<=area.right()-x ? x+4 : std::max<double>(area.left(),x-4-legendWidth);
            labelX=std::min(labelX,std::max<double>(area.left(),area.right()-legendWidth));
            QRectF labelRect;
            for(std::size_t lane=0;lane<6;++lane){
                if(labelLanes.size()<=lane)labelLanes.resize(lane+1);
                const QRectF candidate(labelX,area.top()+2+double(lane)*(textHeight+1),
                    std::max(1.0,std::min<double>(legendWidth,area.right()-labelX)),textHeight);
                bool overlaps=false;
                for(const auto& used:labelLanes[lane])if(used.intersects(candidate)){overlaps=true;break;}
                if(!overlaps){labelLanes[lane].push_back(candidate);labelRect=candidate;break;}
            }
            if(labelRect.isNull())labelRect=QRectF(labelX,area.top()+2,std::max(1.0,std::min<double>(legendWidth,area.right()-labelX)),textHeight);
            const auto valueWidth=fontMetrics().horizontalAdvance(valueText);
            const auto spaceWidth=fontMetrics().horizontalAdvance(QStringLiteral(" "));
            painter.setPen(tone);
            if(valueWidth>labelRect.width()){
                // 极窄时数值也要完整：允许文字越过预留矩形，但保持在绘图区内。
                painter.drawText(QRectF(std::max<double>(area.left(),area.right()-valueWidth),labelRect.top(),valueWidth,textHeight),
                    Qt::AlignLeft|Qt::AlignTop,valueText);
            }else{
                const double valueLeft=labelRect.left()+labelRect.width()-valueWidth;
                if(!labelText.isEmpty()){
                    const double labelWidth=std::max(0.0,valueLeft-labelRect.left()-spaceWidth);
                    if(labelWidth>=fontMetrics().horizontalAdvance(QStringLiteral("…")))
                        painter.drawText(QRectF(labelRect.left(),labelRect.top(),labelWidth,textHeight),
                            Qt::AlignLeft|Qt::AlignTop,
                            fontMetrics().elidedText(labelText,Qt::ElideRight,std::max(1,int(labelWidth))));
                }
                painter.drawText(QRectF(valueLeft,labelRect.top(),valueWidth,textHeight),Qt::AlignLeft|Qt::AlignTop,valueText);
            }
            if(candidate){painter.setPen(colors.marker);painter.drawText(QRectF(area.left(),area.top()+4,area.width(),textHeight),Qt::AlignCenter,locale.toString(value,'g',6));}
        }
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        // 传递节点拖动：X 改标量，Y 改不透明度；拖动期间持续预览。
        if(m_transferDrag>=0){
            const auto area=GetPlotArea();
            const double scalar=ValueAt(event->pos().x());
            const double alpha=area.height()>0?std::clamp(1.0-(event->pos().y()-area.top())/area.height(),0.0,1.0):0.0;
            if(m_owner.onTransferMove){
                const int index=m_owner.onTransferMove(m_transferDrag,scalar,alpha,false);
                if(index>=0){m_transferDrag=index;m_owner.m_transferSelected=index;}
            }
            setCursor(Qt::SizeAllCursor);
            if(m_transferDrag>=0 && m_transferDrag<m_owner.m_transferNodes.size())
                QToolTip::showText(event->globalPos(),TransferTooltip(m_transferDrag),this);
            update();return;
        }
        if(!m_dragKey.isEmpty()) {
            if(m_dragSource!=GetSourceStamp() || !m_owner.onMarker){CancelInteraction();return;}
            m_candidate=ValueAt(event->pos().x());static_cast<MarkerInput*>(m_owner.m_markerValue)->SetNumber(m_candidate);
            setCursor(Qt::SizeHorCursor);
            std::cout<<"MARKERDRAG move key="<<m_dragKey.toStdString()<<" candidate="<<m_candidate<<'\n';
            update();return;
        }
        if(TransferActive()){
            const int hit=TransferHit(event->pos());
            if(hit>=0){
                setCursor(Qt::SizeAllCursor);setToolTip({});
                QToolTip::showText(event->globalPos(),TransferTooltip(hit),this);
                return;
            }
            QToolTip::hideText();
        }
        // 悬停在可拖动标线附近时给出水平调整光标。
        setCursor(Qt::ArrowCursor);
        const auto edgesForCursor=m_owner.m_data["edges"].toArray();
        if(edgesForCursor.size()>=2 && m_owner.onMarker){
            const auto low=m_hasRange?m_low:edgesForCursor.first().toDouble(),high=m_hasRange?m_high:edgesForCursor.last().toDouble();
            const auto area=GetPlotArea();
            if(high>low && area.width()>0 && area.top()<=event->pos().y() && event->pos().y()<=area.bottom())
                for(const auto value:m_owner.m_data["markers"].toArray()){
                    const auto marker=value.toObject();if(!marker["editable"].toBool())continue;
                    const auto x=area.left()+area.width()*(marker["value"].toDouble()-low)/(high-low);
                    if(std::abs(event->pos().x()-x)<=10){setCursor(Qt::SizeHorCursor);break;}
                }
        }
        const auto counts=m_owner.m_data["counts"].toArray(),edges=m_owner.m_data["edges"].toArray();
        const auto i=GetBin(event->pos(),counts.size());
        if(i>=0 && edges.size()==counts.size()+1) {
            const auto comparison=m_owner.m_data["comparisonCounts"].toArray();
            auto text=QString("[%1, %2%3 · %4 %5").arg(edges[i].toDouble()).arg(edges[i+1].toDouble()).arg(i==counts.size()-1 ? "]" : ")").arg(counts[i].toDouble()).arg(m_owner.m_data["yUnit"].toString());
            if(comparison.size()==counts.size())text+=QString(" · 源 %1 / 候选 %2").arg(counts[i].toDouble()).arg(comparison[i].toDouble());
            setToolTip(text);
        } else setToolTip({});
    }
    void mousePressEvent(QMouseEvent* event) override {
        if(event->button()==Qt::RightButton && TransferActive()){
            const int hit=TransferHit(event->pos());
            if(hit>=0 && m_owner.onTransferRemove){m_owner.CancelInteraction();setFocus();m_owner.onTransferRemove(hit);}
            return;
        }
        if(event->button()!=Qt::LeftButton)return;m_owner.CancelInteraction();setFocus();
        if(TransferActive()){
            const int hit=TransferHit(event->pos());
            if(hit>=0){
                m_transferDrag=hit;m_owner.m_transferSelected=hit;
                if(m_owner.onTransferSelect)m_owner.onTransferSelect(hit);
                setCursor(Qt::SizeAllCursor);
                return;
            }
        }
        const auto edges=m_owner.m_data["edges"].toArray();if(edges.size()<2)return;
        const auto low=m_hasRange?m_low:edges.first().toDouble(),high=m_hasRange?m_high:edges.last().toDouble();
        if(m_owner.onMarker && high>low)for(const auto value:m_owner.m_data["markers"].toArray()) {
            const auto marker=value.toObject();if(!marker["editable"].toBool())continue;
            const auto area=GetPlotArea();
            const auto x=area.left()+area.width()*(marker["value"].toDouble()-low)/(high-low);
            if(area.width()>0 && std::abs(event->pos().x()-x)<=10 && area.top()<=event->pos().y() && event->pos().y()<=area.bottom()) {
                m_dragKey=marker["key"].toString(marker["label"].toString());m_candidate=marker["value"].toDouble();m_dragSource=GetSourceStamp();m_dragMode=m_owner.GetInteractionMode();
                setCursor(Qt::SizeHorCursor);
                std::cout<<"MARKERDRAG press key="<<m_dragKey.toStdString()<<" value="<<m_candidate<<" mode="<<m_dragMode.toStdString()<<'\n';
                return;
            }
        }
        m_pressX=event->pos().x();m_pressBin=GetBin(event->pos(),edges.size()-1);m_pressSource=GetSourceStamp();m_pressMode=m_owner.GetInteractionMode();
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if(event->button()==Qt::LeftButton && TransferActive()){
            const int hit=TransferHit(event->pos());
            if(hit>=0){
                if(m_owner.onTransferColorPick)m_owner.onTransferColorPick(hit);
                return;
            }
            const auto area=GetPlotArea();
            if(area.contains(event->pos()) && m_owner.onTransferAdd){
                const double scalar=ValueAt(event->pos().x());
                const double alpha=area.height()>0?std::clamp(1.0-(event->pos().y()-area.top())/area.height(),0.0,1.0):0.0;
                const int index=m_owner.onTransferAdd(scalar,alpha);
                if(index>=0){m_owner.m_transferSelected=index;if(m_owner.onTransferSelect)m_owner.onTransferSelect(index);}
                return;
            }
        }
        QWidget::mouseDoubleClickEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if(event->button()!=Qt::LeftButton)return;
        if(m_transferDrag>=0){
            const auto area=GetPlotArea();
            const double scalar=ValueAt(event->pos().x());
            const double alpha=area.height()>0?std::clamp(1.0-(event->pos().y()-area.top())/area.height(),0.0,1.0):0.0;
            const int index=m_transferDrag;m_transferDrag=-1;
            if(m_owner.onTransferMove)m_owner.onTransferMove(index,scalar,alpha,true);
            QToolTip::hideText();setCursor(Qt::ArrowCursor);update();
            return;
        }
        if(!m_dragKey.isEmpty()){
            const auto key=m_dragKey;const auto value=m_candidate;const auto source=m_dragSource;const auto mode=m_dragMode;CancelInteraction();const auto callback=m_owner.onMarker;
            setCursor(Qt::ArrowCursor);
            const bool submitted=source==GetSourceStamp() && m_owner.GetInteractionMode()==mode && callback;
            std::cout<<"MARKERDRAG release key="<<key.toStdString()<<" value="<<value<<" submitted="<<(submitted?1:0)<<'\n';
            if(submitted)callback(key,value);
            return;
        }
        // 传递节点模式下空白单击不启用区间选择，避免与节点编辑混淆。
        if(TransferActive())return;
        const auto edges=m_owner.m_data["edges"].toArray();const auto i=GetBin(event->pos(),edges.size()-1);
        const auto select=m_owner.onInterval;
        const auto pressBin=m_pressBin;const auto pressSource=m_pressSource;const auto pressMode=m_pressMode;const auto pressX=m_pressX;m_pressBin=-1;
        if(i>=0 && pressBin>=0 && select && pressSource==GetSourceStamp()
            && m_owner.GetInteractionMode()==pressMode && m_owner.GetInteractionMode()!="查看分布") {
            if(std::abs(event->pos().x()-pressX)>4)select(std::min(ValueAt(pressX),ValueAt(event->pos().x())),std::max(ValueAt(pressX),ValueAt(event->pos().x())));
            else select(edges[i].toDouble(),edges[i+1].toDouble());
        }
    }
    void wheelEvent(QWheelEvent* event) override {
        const auto edges=m_owner.m_data["edges"].toArray();if(edges.size()<2)return;
        const auto low=m_hasRange?m_low:edges.first().toDouble(),high=m_hasRange?m_high:edges.last().toDouble();
        const auto center=ValueAt(event->pos().x()),factor=event->angleDelta().y()>0?0.8:1.25;
        m_low=std::max(edges.first().toDouble(),center-(center-low)*factor);m_high=std::min(edges.last().toDouble(),center+(high-center)*factor);
        if(m_high>m_low){m_owner.CancelInteraction();m_hasRange=true;update();}event->accept();
    }
    void keyPressEvent(QKeyEvent* event) override {
        if(event->key()==Qt::Key_Home && event->modifiers()==Qt::NoModifier){m_hasRange=false;m_owner.CancelInteraction();update();return;}
        if(event->key()==Qt::Key_Escape){CancelInteraction();m_owner.CancelInteraction();return;}
        if(TransferActive()){
            const auto& nodes=m_owner.m_transferNodes;
            const int selected=std::clamp(m_owner.m_transferSelected,0,qMax(0,nodes.size()-1));
            if(!nodes.isEmpty()){
                const auto node=nodes[selected].toArray();
                const auto edges=m_owner.m_data["edges"].toArray();
                const double domainLow=edges.isEmpty()?0:edges.first().toDouble(),domainHigh=edges.isEmpty()?1:edges.last().toDouble();
                if(event->key()==Qt::Key_Delete){
                    if(m_owner.onTransferRemove)m_owner.onTransferRemove(selected);
                    event->accept();return;
                }
                if(event->key()==Qt::Key_PageUp || event->key()==Qt::Key_PageDown){
                    if(nodes.size()>1){
                        const int delta=event->key()==Qt::Key_PageDown?1:nodes.size()-1;
                        const int next=(selected+delta)%nodes.size();
                        m_owner.m_transferSelected=next;
                        if(m_owner.onTransferSelect)m_owner.onTransferSelect(next);
                    }
                    event->accept();return;
                }
                if(event->key()==Qt::Key_Left || event->key()==Qt::Key_Right
                    || event->key()==Qt::Key_Up || event->key()==Qt::Key_Down){
                    const double scale=event->modifiers().testFlag(Qt::ShiftModifier)?0.1:1.0;
                    double scalar=node[0].toDouble(),alpha=node[4].toDouble();
                    if(event->key()==Qt::Key_Left)scalar-=(domainHigh-domainLow)/1000.0*scale;
                    else if(event->key()==Qt::Key_Right)scalar+=(domainHigh-domainLow)/1000.0*scale;
                    else if(event->key()==Qt::Key_Up)alpha+=0.01*scale;
                    else alpha-=0.01*scale;
                    if(m_owner.onTransferMove){
                        const int index=m_owner.onTransferMove(selected,scalar,std::clamp(alpha,0.0,1.0),true);
                        if(index>=0)m_owner.m_transferSelected=index;
                    }
                    event->accept();return;
                }
            }
        }
        if(m_owner.GetInteractionMode()=="查看分布"){QWidget::keyPressEvent(event);return;}
        if(event->key()==Qt::Key_Left || event->key()==Qt::Key_Right) {
            if(m_dragKey.isEmpty())for(const auto value:m_owner.m_data["markers"].toArray()){const auto marker=value.toObject();if(marker["editable"].toBool()){m_dragKey=marker["key"].toString(marker["label"].toString());m_candidate=marker["value"].toDouble();m_dragSource=GetSourceStamp();m_dragMode=m_owner.GetInteractionMode();break;}}
            if(!m_dragKey.isEmpty() && m_dragSource==GetSourceStamp()){const auto edges=m_owner.m_data["edges"].toArray();const auto step=edges.size()>1?(edges.last().toDouble()-edges.first().toDouble())/100.0:1.0;m_candidate+=event->key()==Qt::Key_Right?step:-step;update();}return;
        }
        if(event->key()==Qt::Key_Return || event->key()==Qt::Key_Enter){CommitCandidate();return;}
        QWidget::keyPressEvent(event);
    }
    void focusOutEvent(QFocusEvent* event) override {CancelInteraction();QWidget::focusOutEvent(event);}
    void hideEvent(QHideEvent* event) override {CancelInteraction();QWidget::hideEvent(event);}
private:
    BusinessStatistics& m_owner;
    QJsonArray m_edges;
    bool m_hasRange=false;
    double m_low=0,m_high=1,m_candidate=0;
    QString m_dragKey,m_dragMode,m_pressMode;
    QJsonObject m_dragSource,m_pressSource;
    int m_pressX=0,m_pressBin=-1;
    int m_transferDrag=-1;
    bool TransferActive() const {return m_owner.m_transferEditing && m_owner.m_transferNodes.size()>=2
        && m_owner.GetInteractionMode()!="查看分布";}
    QPointF TransferPoint(const QJsonArray& node) const
    {
        const auto edges=m_owner.m_data["edges"].toArray();
        const double low=m_hasRange?m_low:edges.isEmpty()?0.0:edges.first().toDouble();
        const double high=m_hasRange?m_high:edges.isEmpty()?1.0:edges.last().toDouble();
        const auto area=GetPlotArea();
        if(high<=low || area.width()<=0 || area.height()<=0)return {};
        return QPointF(area.left()+area.width()*(node[0].toDouble()-low)/(high-low),
            area.bottom()-qBound(0.0,node[4].toDouble(),1.0)*area.height());
    }
    int TransferHit(const QPoint& point) const
    {
        if(!TransferActive())return -1;
        int best=-1;double bestDistance=10.0;
        for(int index=0;index<m_owner.m_transferNodes.size();++index){
            const auto node=m_owner.m_transferNodes[index].toArray();
            if(node.size()<5)continue;
            const auto center=TransferPoint(node);
            const double distance=std::hypot(center.x()-point.x(),center.y()-point.y());
            if(distance<=bestDistance){bestDistance=distance;best=index;}
        }
        return best;
    }
    QString TransferTooltip(int index) const
    {
        if(index<0 || index>=m_owner.m_transferNodes.size())return {};
        const auto node=m_owner.m_transferNodes[index].toArray();
        if(node.size()<5)return {};
        const QColor color=QColor::fromRgbF(qBound(0.0,node[1].toDouble(),1.0),
            qBound(0.0,node[2].toDouble(),1.0),qBound(0.0,node[3].toDouble(),1.0));
        return QString("值 %1 / 不透明度 %2 / 颜色 %3")
            .arg(QString::number(node[0].toDouble(),'g',7))
            .arg(QString::number(node[4].toDouble(),'g',4))
            .arg(color.name().toUpper());
    }
    QRectF GetPlotArea() const {const int textHeight=fontMetrics().height()+2;const int top=textHeight+6,bottom=m_owner.m_compact?textHeight+8:textHeight*2+8;
        // 传递函数编辑时右侧留出 0–100% 不透明度刻度，不与左侧体素数量轴混用。
        const int right=m_owner.m_transferEditing?68:8;
        return QRectF(46,top,std::max(0,width()-46-right),std::max(0,height()-top-bottom));}
    void CommitCandidate(){if(m_dragKey.isEmpty() || m_dragSource!=GetSourceStamp() || m_dragMode!=m_owner.GetInteractionMode())return;const auto key=m_dragKey;const auto value=m_candidate;const auto source=m_dragSource;const auto mode=m_dragMode;CancelInteraction();const auto callback=m_owner.onMarker;if(source==GetSourceStamp() && mode==m_owner.GetInteractionMode() && callback)callback(key,value);}
    QJsonObject GetSourceStamp() const {
        const auto edges=m_owner.m_data["edges"].toArray();QJsonArray modes;for(const auto& mode:m_owner.m_interactionModes)modes.append(mode);
        return {{"cacheKey",m_owner.m_data["cacheKey"]},{"description",m_owner.m_data["description"]},{"context",m_owner.m_interactionContext},{"modes",modes},{"mode",m_owner.GetInteractionMode()},{"edges",edges},
            {"low",m_hasRange?m_low:edges.isEmpty()?0:edges.first().toDouble()},{"high",m_hasRange?m_high:edges.isEmpty()?0:edges.last().toDouble()}};
    }
    double ValueAt(int x) const {
        const auto edges=m_owner.m_data["edges"].toArray();const auto area=GetPlotArea();if(edges.size()<2 || area.width()<=0)return 0;
        const auto low=m_hasRange?m_low:edges.first().toDouble(),high=m_hasRange?m_high:edges.last().toDouble();
        return low+(high-low)*std::clamp((x-area.left())/area.width(),0.,1.);
    }
    int GetBin(const QPoint& point,int count) const {
        const auto edges=m_owner.m_data["edges"].toArray();
        if(count<=0 || edges.size()!=count+1 || GetPlotArea().width()<=0 || GetPlotArea().height()<=0 || !GetPlotArea().contains(point))return -1;
        const auto value=ValueAt(point.x());
        int low=0,high=count;while(low+1<high){const auto middle=(low+high)/2;if(value>=edges[middle].toDouble())low=middle;else high=middle;}return low;
    }
};
BusinessStatistics::BusinessStatistics(QWidget* parent):QWidget(parent)
{
    setObjectName("businessStatistics");auto* layout=new QVBoxLayout(this);layout->setContentsMargins(14,10,14,10);layout->setSpacing(8);
    // Wave R4：标题与来源收进暗色卡片，分析结果显示为清晰的两级层次。
    auto* headingCard=new QWidget(this);headingCard->setObjectName("statisticsHeadingCard");
    headingCard->setProperty("statisticsCard",true);
    auto* headingLayout=new QVBoxLayout(headingCard);headingLayout->setContentsMargins(10,8,10,8);headingLayout->setSpacing(4);
    m_title=new QLabel(headingCard);m_title->setObjectName("statisticsTitle");m_description=new QLabel(headingCard);m_description->setWordWrap(false);m_description->setObjectName("statisticsProvenance");
    m_description->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);m_description->setMaximumHeight(m_description->fontMetrics().height()+2);
    // 来源描述不常驻显示；完整说明保留在“信息”按钮 tooltip 与无障碍描述中。
    m_description->hide();
    headingLayout->addWidget(m_title);headingLayout->addWidget(m_description);
    layout->addWidget(headingCard);
    m_tabs=new QTabWidget(this);m_tabs->setObjectName("statisticsContentTabs");m_tabs->setTabBarAutoHide(true);layout->addWidget(m_tabs,1);
    auto* chart=new QWidget(m_tabs);auto* chartLayout=new QVBoxLayout(chart);chartLayout->setContentsMargins(0,0,0,0);chartLayout->setSpacing(2);
    m_controlsRow=new QWidget(chart);m_controlsRow->setObjectName("histogramControls");
    auto* controls=new QHBoxLayout(m_controlsRow);controls->setContentsMargins(0,0,0,0);m_controls=controls;m_interaction=new QComboBox(m_controlsRow);m_interaction->setObjectName("histogramInteraction");m_interaction->addItem("查看分布");m_interaction->setMinimumContentsLength(2);m_interaction->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);controls->addWidget(m_interaction,1);
    auto* reset=new QToolButton(chart);reset->setText("适配坐标");reset->setAccessibleName("适配直方图坐标轴");reset->setObjectName("resetHistogramRange");controls->addWidget(reset);chartLayout->addWidget(m_controlsRow);
    m_info=new QToolButton(chart);m_info->setObjectName("histogramInfo");m_info->setText("信息");m_info->setAccessibleName("分布来源、采样与有效范围");controls->addWidget(m_info);
    m_plot=new Plot(*this);m_plot->setToolTip("滚轮缩放坐标轴；先选择用途，再点击区间或拖动可编辑标记。Esc 取消标记编辑。");chartLayout->addWidget(m_plot,1);
    m_markerRow=new QWidget(chart);auto* markerRow=new QHBoxLayout(m_markerRow);m_markerLayout=markerRow;markerRow->setContentsMargins(0,0,0,0);
    m_markerValue=new MarkerInput(m_markerRow);m_markerValue->setObjectName("histogramMarkerValue");m_markerValue->setPlaceholderText("阈值候选值");markerRow->addWidget(m_markerValue,1);
    m_applyMarker=new QPushButton("确认",m_markerRow);m_applyMarker->setAccessibleName("确认当前用途的阈值候选");m_applyMarker->setObjectName("applyHistogramMarker");markerRow->addWidget(m_applyMarker);chartLayout->addWidget(m_markerRow);m_markerRow->hide();m_markerValue->hide();m_applyMarker->hide();
    connect(m_interaction,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{CancelInteraction();const bool editing=GetInteractionMode()!="查看分布";m_markerValue->setEnabled(editing);m_applyMarker->setEnabled(editing);});
    connect(m_markerValue,&QLineEdit::textEdited,this,[this]{if(m_markerEditKey.isEmpty()){for(const auto item:m_data["markers"].toArray()){const auto marker=item.toObject();if(marker["editable"].toBool()){m_markerEditKey=marker["key"].toString(marker["label"].toString());m_markerEditSource=m_plot->SourceStamp();break;}}}});
    connect(m_applyMarker,&QPushButton::clicked,this,[this]{
        bool ok=false;const auto value=static_cast<MarkerInput*>(m_markerValue)->GetNumber(&ok);const auto key=m_markerEditKey;const auto source=m_markerEditSource;
        if(!ok || !std::isfinite(value) || key.isEmpty() || source!=m_plot->SourceStamp() || GetInteractionMode()=="查看分布"){CancelInteraction();return;}
        bool editable=false;for(const auto item:m_data["markers"].toArray()){const auto marker=item.toObject();if(marker["key"].toString(marker["label"].toString())==key && marker["editable"].toBool())editable=true;}
        const auto callback=onMarker;CancelInteraction();if(editable && callback)callback(key,value);
    });
    connect(m_markerValue,&QLineEdit::returnPressed,m_applyMarker,&QPushButton::click);
    connect(reset,&QToolButton::clicked,this,[this]{m_plot->ResetRange();});m_tabs->addTab(chart,"直方图");
    m_table=new QTreeWidget(this);m_table->setObjectName("businessResultTable");m_table->setRootIsDecorated(false);
    m_table->setAlternatingRowColors(true);m_table->setUniformRowHeights(true);m_table->hide();
    connect(m_table,&QTreeWidget::itemClicked,this,[this](QTreeWidgetItem* item,int){if(onRow)onRow(item->data(0,Qt::UserRole).toInt());});
    m_timer.setSingleShot(true);connect(&m_timer,&QTimer::timeout,this,[this]{ReadBlock();});
}
void BusinessStatistics::SetHistogram(const QJsonObject& data)
{
    StopRead();m_key.clear();ResetPresentation();
    m_state=data["counts"].toArray().isEmpty()?State::Empty:State::Ready;Present(data);
}
void BusinessStatistics::Present(const QJsonObject& data)
{
    if(data!=m_data)CancelInteraction();
    m_data=data;
    if(m_derivedGrayMarkers)m_data["markers"]=DerivedMarkers(m_data["markers"].toArray());
    m_title->setText(data["title"].toString());
    const auto description=data["description"].toString()+(data["comparisonCounts"].toArray().isEmpty()?QString():QString(" · 源：实心；候选：纹理"));
    m_description->setText(QFontMetrics(m_description->font()).elidedText(description,Qt::ElideRight,std::max(1,m_description->width())));m_description->setToolTip(description);
    m_info->setToolTip(data["title"].toString()+"\n"+description);m_description->hide();
    m_plot->setAccessibleDescription(data["title"].toString()+"；横轴："+data["xUnit"].toString()+"；纵轴："+data["yUnit"].toString()+"；"+description);
    m_plot->setVisible(!data["counts"].toArray().isEmpty() || m_state==State::Loading);m_plot->update();
}
void BusinessStatistics::ResetPresentation(){CancelInteraction();onInterval={};onRow={};onMarker={};m_tableRows={};m_tableHeadings.clear();m_table->clear();if(m_tableTab>=0){m_tabs->removeTab(m_tableTab);m_tableTab=-1;}m_table->hide();m_tabs->tabBar()->hide();}
void BusinessStatistics::SetMessage(const QString& title,const QString& message){SetHistogram({{"title",title},{"description",message}});}
void BusinessStatistics::SetTable(const QStringList& headings,const QJsonArray& rows)
{
    if(rows==m_tableRows && headings.size()==m_tableHeadings.size() && std::equal(headings.cbegin(),headings.cend(),m_tableHeadings.cbegin()))return;
    m_tableRows=rows;m_tableHeadings=headings;
    if(!headings.isEmpty() && m_tableTab<0)m_tableTab=m_tabs->addTab(m_table,"结果列表");
    m_tabs->tabBar()->setVisible(m_tableTab>=0);
    if(headings.isEmpty() && m_tableTab>=0){m_tabs->removeTab(m_tableTab);m_tableTab=-1;return;}
    m_table->clear();m_table->setHeaderLabels(headings);
    for(int i=0;i<rows.size();++i){QStringList cells;for(const auto value:rows[i].toArray())cells.append(value.isString()?value.toString():value.isNull()?"未测":QString::number(value.toDouble(),'g',8));auto* item=new QTreeWidgetItem(m_table,cells);item->setData(0,Qt::UserRole,i);}
    m_table->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    if(m_data["counts"].toArray().isEmpty() && !headings.isEmpty())m_tabs->setCurrentIndex(1);
}
void BusinessStatistics::StopRead(){++m_generation;m_timer.stop();m_read={};}
void BusinessStatistics::Cancel(){StopRead();CancelInteraction();onInterval={};onRow={};onMarker={};if(m_state==State::Loading){m_state=State::Cancelled;m_data["status"]="Cancelled";m_key.clear();}}
void BusinessStatistics::SetCompact(bool compact)
{
    m_compact=compact;if(auto* card=findChild<QWidget*>("statisticsHeadingCard"))card->setVisible(!compact);m_title->setVisible(!compact);m_description->hide();m_description->setMaximumHeight(m_description->fontMetrics().height()+2);
    // 图册主图没有查看分布/适配坐标/信息工具行；完整统计窗口保留这些控件。
    m_controlsRow->setVisible(!compact);
    if(compact)m_markerRow->hide();
    m_plot->setMinimumHeight(150);
}
void BusinessStatistics::SetDerivedGrayMarkers(bool enabled,bool editable)
{
    if(m_derivedGrayMarkers==enabled && m_derivedEditable==editable)return;
    m_derivedGrayMarkers=enabled;m_derivedEditable=editable;
    m_data["markers"]=DerivedMarkers(m_data["markers"].toArray());
    if(m_plot)m_plot->update();
}
QJsonArray BusinessStatistics::DerivedMarkers(const QJsonArray& markers) const
{
    QJsonArray base;
    for(const auto value:markers)if(!value.toObject()["key"].toString().startsWith("derived:"))base.append(value);
    const auto counts=m_data["counts"].toArray(),edges=m_data["edges"].toArray();
    if(!m_derivedGrayMarkers || counts.size()<8 || edges.size()!=counts.size()+1)return base;
    // 背景/材料取最强两个峰，只作标线；阈值仍由参数页明确提交。
    int first=0;for(int i=1;i<counts.size();++i)if(counts[i].toDouble()>counts[first].toDouble())first=i;
    int second=-1;for(int i=0;i<counts.size();++i){if(std::abs(i-first)<2)continue;if(second<0 || counts[i].toDouble()>counts[second].toDouble())second=i;}
    if(second<0)return base;
    const auto lower=std::min(first,second),upper=std::max(first,second);
    const auto center=[&](int bin){return (edges[bin].toDouble()+edges[bin+1].toDouble())*0.5;};
    const auto has=[&base](const QString& label){for(const auto value:base)if(value.toObject()["label"].toString()==label)return true;return false;};
    QJsonArray next;
    if(!has("背景"))next.append(QJsonObject{{"label","背景"},{"key","derived:background"},{"value",center(lower)},{"tone","comparison"},{"editable",m_derivedEditable}});
    if(!has("材料"))next.append(QJsonObject{{"label","材料"},{"key","derived:material"},{"value",center(upper)},{"tone","comparison"},{"editable",m_derivedEditable}});
    for(const auto value:base)next.append(value);
    return next;
}
void BusinessStatistics::UpdateMarkerValue(const QString& key,double value)
{
    auto markers=m_data["markers"].toArray();
    bool changed=false;
    for(int index=0;index<markers.size();++index){
        const auto marker=markers[index].toObject();
        if(marker["key"].toString()!=key)continue;
        auto updated=marker;updated["value"]=value;markers[index]=updated;changed=true;
    }
    if(!changed)return;
    m_data["markers"]=markers;
    if(m_plot)m_plot->update();
}
void BusinessStatistics::SetInteractionModes(const QStringList& modes)
{
    QStringList next{"查看分布"};next.append(modes);
    QStringList old;for(int i=0;i<m_interaction->count();++i)old.append(m_interaction->itemText(i));
    if(next.size()==old.size() && std::equal(next.cbegin(),next.cend(),old.cbegin()))return;
    CancelInteraction();m_interactionModes=modes;m_autoModeSelected=false;
    const auto selected=m_interaction->currentText();const QSignalBlocker blocker(m_interaction);m_interaction->clear();m_interaction->addItems(next);
    m_interaction->setCurrentIndex(std::max(0,m_interaction->findText(selected)));
}
void BusinessStatistics::SetInteractionContext(const QString& context){if(m_interactionContext==context)return;m_interactionContext=context;CancelInteraction();}
void BusinessStatistics::CancelInteraction()
{
    m_plot->CancelInteraction();m_markerEditKey.clear();m_markerEditSource={};
    // 重复 Stop/析构只恢复现有标记，避免先清空再回填触发两次数值及可访问性通知。
    for(const auto value:m_data["markers"].toArray()) {
        const auto marker=value.toObject();
        if(marker["editable"].toBool()){static_cast<MarkerInput*>(m_markerValue)->SetNumber(marker["value"].toDouble());return;}
    }
    m_markerValue->clear();
}
void BusinessStatistics::SelectInteractionMode(const QString& mode, bool force){if(m_autoModeSelected && !force)return;const auto index=m_interaction->findText(mode);if(index<0)return;m_autoModeSelected=true;m_interaction->setCurrentIndex(index);}
QString BusinessStatistics::GetInteractionMode() const{return m_interaction->currentText();}
void BusinessStatistics::ShowTable(){if(m_tableTab>=0)m_tabs->setCurrentIndex(m_tableTab);}
bool BusinessStatistics::ContainsInterval(double value,double low,double high) const
{
    const auto edges=m_data["edges"].toArray();return value>=low && (value<high || (!edges.isEmpty() && high==edges.last().toDouble() && value==high));
}
void BusinessStatistics::SetMarkers(const QJsonArray& markers){
    const auto all=DerivedMarkers(markers);
    m_plot->ValidateMarkers(markers);
    if(!m_markerEditKey.isEmpty()){bool found=false;for(const auto item:markers){const auto marker=item.toObject();if(marker["key"].toString(marker["label"].toString())==m_markerEditKey && marker["editable"].toBool())found=true;}if(!found)CancelInteraction();}
    if(m_markerEditKey.isEmpty() && !m_markerValue->hasFocus() && !m_markerValue->isModified())for(const auto item:markers){const auto marker=item.toObject();if(marker["editable"].toBool()){static_cast<MarkerInput*>(m_markerValue)->SetNumber(marker["value"].toDouble());break;}}
    const bool editable=std::any_of(markers.begin(),markers.end(),[](const QJsonValue& marker){return marker.toObject()["editable"].toBool();});
    m_markerValue->setVisible(editable);m_markerValue->setAccessibleName("当前用途的阈值候选值");m_applyMarker->setVisible(editable);m_markerRow->setVisible(editable&&!m_inlineMarker&&!m_compact);
    m_markerValue->setEnabled(GetInteractionMode()!="查看分布");m_applyMarker->setEnabled(GetInteractionMode()!="查看分布");
    m_data["markers"]=all;m_plot->update();
}
void BusinessStatistics::SetTransferEditing(bool enabled)
{
    if(m_transferEditing==enabled)return;
    m_transferEditing=enabled;m_plot->CancelInteraction();
    m_plot->setToolTip(enabled
        ? "拖动节点：左右改值，上下改不透明度；双击空白添加；双击节点改颜色；Delete 或右键删除。"
        : "滚轮缩放坐标轴；先选择用途，再点击区间或拖动可编辑标记。Esc 取消标记编辑。");
    if(m_plot)m_plot->update();
}
void BusinessStatistics::SetTransferNodes(const QJsonArray& nodes,int selected)
{
    m_transferNodes=nodes;m_transferSelected=qMax(0,qMin(selected,nodes.size()-1));
    if(m_plot)m_plot->update();
}
QPointF BusinessStatistics::GetTransferNodePosition(int index) const
{
    return m_plot?m_plot->MapTransferNode(index):QPointF();
}
void BusinessStatistics::hideEvent(QHideEvent* event){CancelInteraction();QWidget::hideEvent(event);}
void BusinessStatistics::focusOutEvent(QFocusEvent* event){CancelInteraction();QWidget::focusOutEvent(event);}
void BusinessStatistics::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);if(!m_markerValue)return;
    m_description->setMaximumHeight(m_description->fontMetrics().height()+2);
    const auto description=m_description->toolTip();m_description->setText(m_description->fontMetrics().elidedText(description,Qt::ElideRight,std::max(1,width()-20)));
    const bool inlineValue=width()>=560;if(inlineValue==m_inlineMarker)return;
    m_controls->removeWidget(m_markerValue);m_controls->removeWidget(m_applyMarker);m_markerLayout->removeWidget(m_markerValue);m_markerLayout->removeWidget(m_applyMarker);
    m_inlineMarker=inlineValue;
    if(inlineValue){m_controls->insertWidget(1,m_markerValue,1);m_controls->insertWidget(2,m_applyMarker);}else{m_markerLayout->addWidget(m_markerValue,1);m_markerLayout->addWidget(m_applyMarker);}
    SetMarkers(m_data["markers"].toArray());
}
void BusinessStatistics::StartHistogram(const QString& key,const QString& title,const QString& xUnit,const QString& yUnit,std::function<StatisticsSamples(std::size_t)> read,std::optional<std::array<double,2>> fixedRange)
{
    if(key==m_key && ((m_state==State::Loading && m_read) || ((m_state==State::Ready || m_state==State::Empty) && m_data["cacheKey"]==key)))return;
    StopRead();ResetPresentation();m_key=key;m_jobTitle=title;m_xUnit=xUnit;m_yUnit=yUnit;m_state=State::Loading;m_read=std::move(read);
    m_fixedRange=fixedRange;
    m_offset=0;m_used=0;m_excluded=0;m_maximumOwnerBlockNs=0;m_isCounting=false;m_hasValue=false;m_counts.assign(180,0);m_comparisonCounts.clear();m_jobDescription.clear();
    Present({{"cacheKey",key},{"status","Loading"},{"title",title},{"description","正在读取该精确修订的样本；分块统计不会触发业务算法。"}});m_timer.start(120);
}
void BusinessStatistics::ReadBlock()
{
    if(!m_read || m_state!=State::Loading)return;
    const auto generation=m_generation;
    const auto read=m_read;
    QElapsedTimer blockClock;blockClock.start();
    try {
        const auto block=read(m_offset);
        if(generation!=m_generation || m_state!=State::Loading)return;
        m_jobDescription=block.description;
        for(std::size_t i=0;i<block.values.size();++i) {
            const auto value=block.values[i];if(!std::isfinite(value))continue;
            if(!m_isCounting){
                if(m_fixedRange){m_minimum=(*m_fixedRange)[0];m_maximum=(*m_fixedRange)[1];m_hasValue=true;}
                else if(!m_hasValue){m_minimum=m_maximum=value;m_hasValue=true;}
                else{m_minimum=std::min(m_minimum,value);m_maximum=std::max(m_maximum,value);}
                ++m_used;
            }
            else {const auto bin=std::min<std::size_t>(179,static_cast<std::size_t>(std::max(0.0,(value-m_minimum)/(m_maximum-m_minimum))*180));
                if(!block.groups.empty() && block.groups.at(i)==1){if(m_comparisonCounts.empty())m_comparisonCounts.assign(180,0);m_comparisonCounts[bin]+=block.weights.empty()?1:block.weights.at(i);}
                else m_counts[bin]+=block.weights.empty()?1:block.weights.at(i);}
        }
        if(!m_isCounting)m_excluded+=block.excluded;
        m_maximumOwnerBlockNs=std::max(m_maximumOwnerBlockNs,blockClock.nsecsElapsed());
        if(block.next>m_offset && block.next<block.total){m_offset=block.next;m_timer.start(1);return;}
        if(!m_hasValue){m_state=State::Empty;Present({{"cacheKey",m_key},{"status","Empty"},{"title",m_jobTitle},{"description",m_jobDescription+(block.total==0 ? " · 有效结果：0 个对象，分布为空" : " · 抽样未命中有效样本，不能据此判定范围没有体素")}});StopRead();return;}
        if(!m_isCounting){if(!m_fixedRange && m_minimum==m_maximum){const auto half=std::max(0.5,std::abs(m_minimum)*1e-6);m_minimum-=half;m_maximum+=half;}m_isCounting=true;m_offset=0;m_timer.start(1);return;}
        auto data=HistogramData(m_counts,m_minimum,m_maximum,m_jobTitle,m_jobDescription+QString(" · 有效样本 %1 · 排除 %2").arg(m_used).arg(m_excluded),m_xUnit,m_yUnit);data["cacheKey"]=m_key;
        if(!m_comparisonCounts.empty()){QJsonArray other;for(auto value:m_comparisonCounts)other.append(value);data["comparisonCounts"]=other;}
        data["markers"]=m_data["markers"];data["status"]="Ready";data["maximumOwnerBlockMs"]=m_maximumOwnerBlockNs/1000000.;m_state=State::Ready;Present(data);StopRead();
    } catch(const std::exception& error){if(generation!=m_generation)return;m_state=State::Failed;Present({{"cacheKey",m_key},{"status","Failed"},{"title",m_jobTitle},{"description","统计不可用："+QString::fromUtf8(error.what())+"；可按同一来源重试。"}});StopRead();}
}
}
